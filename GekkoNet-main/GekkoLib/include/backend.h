#pragma once

#include "gekkonet.h"

#include "gekko_types.h"

#include "compression.h"
#include "net.h"
#include "event.h"

#include <memory>
#include <list>
#include <vector>
#include <queue>
#include <chrono>
#include <map>

namespace Gekko {

    enum PlayerStatus {
        Initiating,
        Connected,
        Disconnected,
    };

	struct InputCache {
		Frame last_acked_frame = -1;
		Frame last_input_frame = -1;
		std::vector<InputMsg> packets;

		bool IsValid(Frame current_ack, Frame current_last_input) const;
	};

	struct AdvantageHistory {
	public:
		void Init();

		void Update(Frame frame);

		f32 GetAverageAdvantage();

		void SetLocalAdvantage(i8 adv);

		void SetRemoteAdvantage(i8 adv);

	private:
		static const i32 HISTORY_SIZE = 26;

        i8 _local_frame_adv;

        i8 _remote_frame_adv;

		i8 _local[HISTORY_SIZE];

		i8 _remote[HISTORY_SIZE];
	};

	// The last inputs of a remote player who dropped out.
	struct Dropout {
		Frame last_frame = -1;

		// the inputs of the last frames up to last_frame, oldest first
		std::vector<u8> inputs;

		// this player had dropped the one who reports them
		bool dropped_sender = false;

		// everybody left has the same last_frame, blank inputs follow it
		bool agreed = false;
	};

	class Player
	{
	public:
		Player(Handle phandle, GekkoPlayerType type, NetAddress* addr, u32 magic = 0);

        GekkoPlayerType GetType();

		PlayerStatus GetStatus();

		void SetStatus(PlayerStatus type);

        void SetChecksum(Frame frame, u32 checksum);

	public:
		Handle handle;

		u8 sync_num;

		// quick answers sent to this player since it counts as connected
		u8 sync_answers = 0;

		u16 session_magic;

		NetStats stats;

		NetAddress address;

        std::map<Frame, u32> session_health;

		InputCache input_cache;

		u64 last_input_send_time = 0;

		AdvantageHistory adv_history;

		// The players this one has reported as dropped out. With several players
		// at one address only the first one's fields are used, here and below.
		std::map<Handle, Dropout> reported;

		// it knows our newest report
		bool report_known = false;

		// our report has changed since it was last sent to this player
		bool report_changed = false;

		// it waits for an answer to its report
		bool report_wanted = false;

		u64 last_report_time = 0;

		// when another player first reported this one as dropped out, while we
		// still hear from it. 0: nobody has.
		u64 doubted_since = 0;

		// it has dropped us, we only followed
		bool dropped_us = false;

	private:
        GekkoPlayerType _type;

		PlayerStatus _status;
	};

	class MessageSystem {
	public:
		MessageSystem();

        void Init(u8 num_players, u32 input_size);

		void AddInput(Frame input_frame, Handle player, u8 input[], bool remote = false);

		void AddSpectatorInput(Frame input_frame, u8 input[]);

		void SendPendingOutput(GekkoNetAdapter* host);

		void HandleData(GekkoNetAdapter* host, GekkoNetResult** data, u32 length);

		void SendInputAck(Handle player, Frame frame, i8 local_advantage);

		Frame GetLastAddedInput(bool spectator = false);

		bool CheckStatusActors();

        void SendSessionHealth(Frame frame, u32 checksum);

        void SendNetworkHealth();

        Frame GetLastAddedInputFrom(Handle player);

        std::deque<std::unique_ptr<u8[]>>& GetNetPlayerQueue(Handle player);

        void SetPlayerDisconnectTimeout(u64 timeout_ms);

		u64 TimeSinceEpoch();

		Player* GetPlayerByHandle(Handle handle);

		// the first remote player at this one's address
		Player* GetFirstAtAddress(Player* player);

		// Mark a remote player and everybody else at its address as disconnected.
		void DropPlayer(Player* player);

		// Keep what is known of a dropped player's inputs, up to last_frame.
		void AddDropout(Handle player, Frame last_frame);

		void AddDropoutInput(Handle player, u8 input[]);

		// Whether a player has reported the same dropouts and last frames as ours.
		bool ReportsMatch(Player* player);

		void SendDropoutReports(GekkoNetAdapter* host);

	public:
		std::vector<std::unique_ptr<Player>> locals;

		std::vector<std::unique_ptr<Player>> remotes;

		std::vector<std::unique_ptr<Player>> spectators;

		SessionEventSystem session_events;

        std::map<Frame, u32> local_health;

		// every remote player who dropped out, by handle
		std::map<Handle, Dropout> dropouts;

        struct NetInputQueue {
            Frame last_added_input = -1;
            std::deque<std::unique_ptr<u8[]>> inputs;

            NetInputQueue(const NetInputQueue&) = delete;
            NetInputQueue& operator=(const NetInputQueue&) = delete;

            NetInputQueue(NetInputQueue&&) = default;
            NetInputQueue& operator=(NetInputQueue&&) = default;

            NetInputQueue() = default;

            void TrimToAck(Frame min_ack, u32 max_size);
        };

	private:
		void SendSyncRequest(NetAddress* addr);

		void SendSyncResponse(NetAddress* addr, u16 magic);

		void SendInputsToPeer(Player* peer, GekkoNetAdapter* host, bool spectator);

		std::vector<Handle> GetRemoteHandlesForAddress(NetAddress* addr);

		Frame GetMinLastAckedFrame(bool spectator = false);

		void HandleTooFarBehindActors(bool spectator = false);

        void SendDataToAll(NetData* pkt, GekkoNetAdapter* host, bool spectators_only = false);

        void SendDataTo(NetData* pkt, GekkoNetAdapter* host);

        bool BodyMatchesType(const NetPacket& pkt);

        void ParsePacket(NetAddress& addr, NetPacket& pkt, u32 packet_size);

        void OnSyncRequest(NetAddress& addr, NetPacket& pkt);

        void OnSyncResponse(NetAddress& addr, NetPacket& pkt);

        void OnInputs(NetAddress& addr, NetPacket& pkt);

        void OnInputAck(NetAddress& addr, NetPacket& pkt);

        void OnSessionHealth(NetAddress& addr, NetPacket& pkt);

        void OnNetworkHealth(NetAddress& addr, NetPacket& pkt);

        void OnDropoutReport(NetAddress& addr, NetPacket& pkt);

	private:
		const u32 MAX_INPUT_QUEUE_SIZE = 128;
	    const u32 NUM_TO_SYNC = 4;
		const u32 MAX_DROPOUT_FRAMES = 64;
		const u32 MAX_DROPOUT_SIZE = 512;

		u32 _input_size;

		u16 _session_magic;

        u8  _num_players;

        // input queue for each player for either sending or receiving
        std::vector<NetInputQueue> _net_player_queue;

        // input queue for spectator inputs
        NetInputQueue _net_spectator_queue;

		std::queue<std::unique_ptr<NetData>> _pending_output;

        std::vector<u8> _bin_buffer;

        u64 _last_sent_network_check;

        // silence limit for remote players; 0 = never time them out
        u64 _player_disconnect_timeout;
	};
}
