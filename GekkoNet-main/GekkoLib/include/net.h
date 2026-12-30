#pragma once

#include "gekkonet.h"
#include "gekko_types.h"

#include <memory>
#include <vector>
#include <chrono>
#include <stdexcept>
#include <type_traits>

#include "zpp/serializer.h"

namespace Gekko {
    // zpp input archives declare a `loading` member type, output archives `saving`
    template <typename Archive, typename = void>
    struct IsLoadingArchive : std::false_type {};

    template <typename Archive>
    struct IsLoadingArchive<Archive, std::void_t<typename Archive::loading>> : std::true_type {};

    struct NetAddress {
        NetAddress();
        NetAddress(void* data, u32 size);

        u8* GetAddress();
        u32 GetSize();

        void Copy(NetAddress* other);
        bool Equals(NetAddress& other);

    private:
        std::unique_ptr<u8[]> _data;
        u32 _size;
    };

    enum PacketType : u8 {
        Inputs = 1,
        SpectatorInputs,
        InputAck,
        SyncRequest,
        SyncResponse,
        SessionHealth,
        NetworkHealth,
        DropoutReport
    };

    struct MsgHeader {
        PacketType type;
        u16 magic;

        template <typename Archive, typename Self>
        static void serialize(Archive& a, Self& s) {
            a(s.type, s.magic);
        }
    };

    struct MsgBody : public zpp::serializer::polymorphic {
    };

    struct InputMsg : MsgBody {
        Frame start_frame;
        u16 input_count;
        u16 total_size;
        bool compressed;

        std::vector<u8> inputs;

        void Copy(const InputMsg* other) {
            start_frame = other->start_frame;
            input_count = other->input_count;
            total_size = other->total_size;
            compressed = other->compressed;

            inputs.clear();
            inputs.insert(inputs.begin(), other->inputs.begin(), other->inputs.end());
        }

        // Largest inputs vector we will allocate for. A datagram can't carry
        // more than this, so a bigger length prefix is a lie meant to make us
        // allocate gigabytes before the payload is shown to exist.
        static constexpr zpp::serializer::size_type MAX_WIRE_INPUTS = 65536;

        template <typename Archive, typename Self>
        static void serialize(Archive& a, Self& s) {
            a(s.start_frame, s.input_count, s.total_size, s.compressed);

            if constexpr (IsLoadingArchive<Archive>::value) {
                // same wire format as a(s.inputs): u32 count, then the bytes
                zpp::serializer::size_type size{};
                a(size);
                if (size > MAX_WIRE_INPUTS) {
                    throw std::length_error("input payload length out of range");
                }
                s.inputs.resize(size);
                if (size != 0) {
                    a(zpp::serializer::as_bytes(s.inputs.data(), size));
                }
            } else {
                a(s.inputs);
            }
        }
    };

    struct InputAckMsg : MsgBody {
        Frame ack_frame;
        i8 frame_advantage;

        template <typename Archive, typename Self>
        static void serialize(Archive& a, Self& s) {
            a(s.ack_frame, s.frame_advantage);
        }
    };

    struct SyncMsg : MsgBody {
        u16 rng_data;

        template <typename Archive, typename Self>
        static void serialize(Archive& a, Self& s) {
            a(s.rng_data);
        }
    };

    struct SessionHealthMsg : MsgBody {
        Frame frame;
        u32 checksum;

        template <typename Archive, typename Self>
        static void serialize(Archive& a, Self& s) {
            a(s.frame, s.checksum);
        }
    };

    struct NetworkHealthMsg : MsgBody {
        u64 send_time;
        bool received;

        template <typename Archive, typename Self>
        static void serialize(Archive& a, Self& s) {
            a(s.send_time, s.received);
        }
    };

    // The players the sender has seen drop out, each with their last inputs. What
    // the input message starts and ends with tells their last frame, also when it
    // holds no inputs.
    struct DropoutMsg : MsgBody {
        struct Entry {
            Handle handle = -1;
            // this player had dropped the sender before.
            bool dropped_sender = false;
            InputMsg input;

            template <typename Archive, typename Self>
            static void serialize(Archive& a, Self& s) {
                a(s.handle, s.dropped_sender);
                InputMsg::serialize(a, s.input);
            }
        };

        // the receiver's last report said the same.
        bool settled = false;

        // the sender doesn't know yet that the receiver has this report.
        bool wants_answer = false;

        std::vector<Entry> players;

        template <typename Archive, typename Self>
        static void serialize(Archive& a, Self& s) {
            u8 count = (u8)s.players.size();
            a(s.settled, s.wants_answer, count);
            if constexpr (IsLoadingArchive<Archive>::value) {
                s.players.resize(count);
            }
            for (auto& entry : s.players) {
                Entry::serialize(a, entry);
            }
        }
    };

    struct NetPacket {
        MsgHeader header;
        std::unique_ptr<MsgBody> body;
    };

    struct NetData {
        NetAddress addr;
        NetPacket pkt;
    };

    struct NetStats {
        static const u64 DISCONNECT_TIMEOUT = 5000;
        static const u64 SYNC_MSG_DELAY = 200;
        static const u64 SYNC_ANSWER_INTERVAL = 150;
        static const u64 NET_CHECK_DELAY = 500;
        static const u64 INPUT_RETRY_INTERVAL = 200;
        static const u64 DROPOUT_REPORT_INTERVAL = 50;
        static const u64 DROPOUT_DOUBT_SILENCE = 200;
        static const u64 DROPOUT_DOUBT_LIMIT = 2000;
        static const u32 RTT_HISTORY_SIZE = 10;

        Frame last_acked_frame = -1;
        u64 last_sent_sync_message = 0;
        u64 last_received_message = 0;
        u64 last_received_frame = 0;

        float kb_sent_per_sec = 0;
        float kb_received_per_sec = 0;
        u32 bytes_sent_accum = 0;
        u32 bytes_received_accum = 0;
        u64 last_bandwidth_update = 0;

        std::vector<u16> rtt;

        void AddRTT(u16 rtt_ms);
        void UpdateBandwidth();
        float CalculateJitter();
        float CalculateAvgRTT();
        u32 LastRTT();
    };

    struct NetInputData {
        std::vector<Handle> handles;
        InputMsg input;
    };
}
