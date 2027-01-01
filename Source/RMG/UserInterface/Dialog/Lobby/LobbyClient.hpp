/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 */
#ifndef LOBBYCLIENT_HPP
#define LOBBYCLIENT_HPP

#ifdef NETPLAY

#include <QObject>
#include <QString>
#include <QStringList>
#include <QHash>
#include <QJsonObject>
#include <QJsonArray>
#include <QTimer>
#include <QSet>
#include <QFutureWatcher>

#include <RMG-Core/Cheats.hpp>
#include <RMG-Core/NetplaySave.hpp>
#include <RMG-Core/NetplayControllers.hpp>
#include <RMG-Core/GameOptions.hpp>

#include "LobbyPingMemory.hpp"
#include "LobbyPingTracker.hpp"

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class QWebSocket;
class QUdpSocket;
class QFile;
// Only used by reference in sendProbeBurst's signature; the .cpp includes it.
class QHostAddress;

namespace UserInterface
{
namespace Dialog
{

class LobbyLastMile;

// LobbyClient is the Qt-side wrapper around the WebSocket protocol spoken by
// rmgk-lobby. It owns one QWebSocket plus a UDP socket that talks to the
// server's anchor service (port 6364 on the same host).
//
// Threading: this class lives on the UI thread; QWebSocket/QUdpSocket are
// driven by the Qt event loop. All signals are emitted on the UI thread.
class LobbyClient : public QObject
{
    Q_OBJECT

public:
    enum class ConnectionState
    {
        Disconnected,
        Connecting,
        Authenticating, // WS open, HELLO sent, awaiting HELLO_OK
        Connected,
        Failed,
    };
    Q_ENUM(ConnectionState)

    struct LobbyUser
    {
        quint64 id = 0;
        QString username;
        QString state;           // matches protocol UserState strings
        QString region;
        QString country;         // ISO 3166-1 alpha-2 from the server; "" on old servers
        QString clientVersion;   // peer's self-reported RMG-K build
        QString connection;      // peer's self-reported transport ("wifi"/"lan"/...)
        // User asked the server to withhold their location: country comes back
        // empty and the UI must not fall back to the region badge either. The
        // region string itself still flows for ping estimation.
        bool anonymous = false;
        quint16 pingToServer = 0;
        // Their PC's round trip to the lobby's nearest STUN node, roughly its
        // access link; 0 when unknown (or the server doesn't relay it).
        quint16 lastMile = 0;
        quint64 currentRoomId = 0;
        QString currentRoomName;
        QString searchingRom;    // ROM the user is queued for while state == searching
        bool social = false;     // can receive private messages and challenges
        bool noChallenges = false; // their PC turned challenges off
        // Their PC turned private messages off: only replies to its own and
        // moderators get through.
        bool noPrivateMessages = false;
    };

    // A game option the host turned on (ROOM_UPDATE_GAME_OPTIONS): the pack's
    // id and the host's English label, for clients without the pack, and
    // what the host picked for an option that takes a choice of its own (a
    // stage list's share code), empty for others. Servers from before
    // params drop it (ROOM_STATE gameOptionParams says whether it's kept).
    // paramPresetId and paramPresetLabel name the param when it has a name
    // ("paramPreset": a preset list's id, or "user-" and the id of a list the
    // host saved, with the host's English label or own name), else empty.
    struct LobbyGameOption
    {
        QString id;
        QString label;
        QString param;
        QString paramPresetId;
        QString paramPresetLabel;

        bool operator==(const LobbyGameOption& other) const
        {
            return id == other.id && label == other.label && param == other.param &&
                paramPresetId == other.paramPresetId && paramPresetLabel == other.paramPresetLabel;
        }
    };
    // The "gameOptions" array of ROOM_STATE or a ROOM_LIST entry.
    static QList<LobbyGameOption> parseGameOptions(const QJsonValue& value);
    // Takes the host's custom GameShark codes out of such a list, which
    // carries them beside the options (CustomContent::codeEntries).
    static QList<LobbyGameOption> takeCustomCodes(QList<LobbyGameOption>& options);
    // Their "gameOptionsPreset": the preset those options make up, the same
    // shape as an option; empty id for none (custom options, or a server from
    // before presets).
    static LobbyGameOption parseGameOptionsPreset(const QJsonValue& value);

    struct LobbyRoomSummary
    {
        quint64 id = 0;
        QString name;
        quint64 hostId = 0;
        QString hostName;
        QString romName;
        QString romMd5;
        int players = 0;
        int maxPlayers = 0;
        QString state;
        bool hasPassword = false;
        QStringList playerNames;   // seated players (for Ongoing Matches)
        qint64 startedAtMs = 0;    // match start, unix ms (0 until in-game)
        bool    broadcasting = false; // a player is streaming this match for spectators
        quint64 matchId = 0;          // current match id (set only while broadcasting)
        int viewerCount = 0;
        // Who viewerCount counts, by presence id, where the server names them
        // (viewerListSupported); empty otherwise.
        QList<quint64> viewerIds;
        bool lateJoin = false;        // in game with a free seat a late joiner may take
        bool privateRoom = false;     // made for a challenge; nobody else can join
        // Who the room takes: the highest ping to the host (0 for any), and
        // whether a PC on Wi-Fi is turned away.
        int maxPing = 0;
        bool wiredOnly = false;
        // The host's game options for the next match, or the running one's,
        // and the preset they make up (empty id for none).
        QList<LobbyGameOption> gameOptions;
        LobbyGameOption gameOptionsPreset;
        // The host's custom GameShark codes (takeCustomCodes).
        QList<LobbyGameOption> customCodes;
    };

    struct LobbyMatchPeer
    {
        quint64 userId = 0;
        QString username;
        QString publicIp;
        quint16 publicPort = 0;
        QString localIp;
        int slot = 0;
        bool iceSupported = false;
        // The user whose connection this seat plays through: userId, unless the
        // seat is one of several players on a PC. All of a PC's seats share one
        // ICE peer, so anything about the connection goes by this.
        quint64 peerId = 0;
    };

    // Another player on this PC. The lobby treats them as an ordinary user.
    struct LocalPlayer
    {
        quint64 userId = 0;
        QString name;
        int controller = 1; // 0-indexed input plugin controller; 0 is the owner's
    };

    struct ChatMessage
    {
        QString channel;
        quint64 fromUserId = 0;
        QString fromUsername;
        QString message;
        qint64 serverTimeMs = 0;
        // Sender was a server-authenticated moderator when this was sent.
        // Old servers never send the field, so it stays false.
        bool fromAdmin = false;
        // Spectator chat only: the sender is playing the match being watched.
        bool fromPlayer = false;
        // Spectator chat only: the live replay the line belongs to. Zero from
        // servers that don't say, which have one stream per connection.
        quint64 matchId = 0;
        // Private messages only: who it's for, this client or one of its local
        // players when it was sent to this PC.
        quint64 toUserId = 0;
        QString toUsername;
    };

    // A request to play: to a new private room, or an invite to the sender's room.
    struct Challenge
    {
        quint64 id = 0;
        quint64 fromUserId = 0;
        QString fromUsername;
        quint64 toUserId = 0;
        QString toUsername;
        QString romName;
        QString romMd5;
        QString note;
        qint64 expiresAtMs = 0; // this PC's clock
        bool invite = false;
        QString roomName;
        int roomPlayers = 0;
        int roomMaxPlayers = 0;
        bool roomInGame = false; // an invite's room has a match running
        // The other PC's ping is measured under this id while the challenge is
        // open (the one this PC knows them by); 0 when the lobby set up no
        // ping check.
        quint64 pingPeerUserId = 0;
    };

    explicit LobbyClient(QObject* parent = nullptr);
    ~LobbyClient() override;

    // Connect to a server. wsUrl is like "ws://216.128.157.98:8080/ws".
    // udpAddr is the server's UDP anchor host:port (often the same hostname
    // as wsUrl, port 6364). If empty, derived from wsUrl host + default 6364.
    void connectToServer(const QString& wsUrl, const QString& username,
                         const QStringList& romHashes, const QString& udpAddr = QString());
    void disconnectFromServer();

    // App-wide input watcher feeding the away detection: any key/mouse/touch
    // event counts as activity. Installed on the QApplication in the ctor.
    bool eventFilter(QObject* watched, QEvent* event) override;

    ConnectionState state() const { return m_state; }
    quint64 selfUserId() const { return m_selfUserId; }
    QString selfRegion() const { return m_region; }
    // How this PC reaches the lobby, as HELLO reported it: "lan", "wifi", or
    // empty when it couldn't tell.
    QString selfConnection() const { return m_connection; }
    const QHash<quint64, LobbyUser>& users() const { return m_users; }
    const QHash<quint64, LobbyRoomSummary>& rooms() const { return m_rooms; }

    // A waiting room can also seat a new player. Removals require leaving
    // the room first, and searching locks the whole roster.
    bool localPlayersSupported() const { return m_localPlayersSupported; }
    const QList<LocalPlayer>& localPlayers() const { return m_localPlayers; }
    // The seats this PC needs: its own, plus one per local player.
    int seatsOnThisPc() const { return int(m_localPlayers.size()) + 1; }
    bool isLocalPlayer(quint64 userId) const;
    // This client's own user, or one of its local players.
    bool isOnThisPc(quint64 userId) const { return userId == m_selfUserId || isLocalPlayer(userId); }
    int localPlayerController(quint64 userId) const;
    void addLocalPlayer(const QString& name, int controller, quint64 roomId);
    void removeLocalPlayer(quint64 userId);
    void setLocalPlayerController(quint64 userId, int controller);
    // A seat's connection: its peerId, or its user with a server that sends none.
    static quint64 seatPeerId(const QJsonObject& seat);
    // One entry per connection in a match roster, for anything talking to peers.
    static QList<LobbyMatchPeer> connectionPeers(const QList<LobbyMatchPeer>& peers);

    // Chat. matchId names the live replay a spectator-channel line is for, so
    // the server can tell this connection's streams apart; zero leaves it out.
    void sendChat(const QString& channel, const QString& message, quint64 matchId = 0);
    void requestChatHistory(const QString& channel);
    // asUserId picks who on this PC is talking; zero is this client's own user.
    void sendPrivateMessage(quint64 toUserId, quint64 asUserId, const QString& message);

    // Private messages and challenges work on this server.
    bool socialSupported() const { return m_socialSupported; }

    // A match's players share its spectators' chat on this server. The lobby's
    // operator can turn that off and on while it runs
    // (spectatorChatSupportedChanged).
    bool spectatorChatSupported() const { return m_spectatorChatSupported; }

    // This server says who watches a live replay (LobbyRoomSummary::viewerIds),
    // not only how many.
    bool viewerListSupported() const { return m_viewerListSupported; }

    // Game settings presets this lobby offers on top of the packs' own, which
    // its operator adds, changes and takes back while it runs (HELLO_OK
    // "gameRulesets", then GAME_RULESETS, each one the whole set): the message's
    // data as compact JSON, { "rulesets": [...], "hidden": [...] }, with what
    // isn't shaped like a ruleset left out. A lobby that has taken all of them
    // back gives empty arrays; an empty string is no connection, or a lobby
    // without rulesets.
    // What the packs make of them is CoreSetGameOptionRulesets's business.
    const QByteArray& gameRulesets() const { return m_gameRulesets; }

    // This lobby closes matches nobody plays and rooms nobody uses (HELLO_OK
    // "idleClose"), warning first (idleWarning). It can't see the game, so
    // each PC says when its controllers were played. Both sends do nothing on
    // a lobby that doesn't say so.
    bool idleCloseSupported() const { return m_idleCloseSupported; }
    // This PC is in match matchId and had input in it: when the match starts
    // here, then at most once a minute while it plays, and at once on the first
    // input after a warning. Never while nothing is pressed.
    void sendMatchActivity(quint64 matchId);
    // The "I'm still here" answer to a waiting room's warning.
    void sendRoomStillHere(quint64 roomId);

    // Challenges. From inside a room the server makes this an invite to it and
    // ignores the ROM.
    void sendChallenge(quint64 toUserId, const QString& romName, const QString& romMd5,
                       const QString& note, bool liveReplay);
    void cancelChallenge(quint64 challengeId);
    void respondToChallenge(quint64 challengeId, bool accept);
    // Measure the sender's ping while an incoming challenge is shown. Left to
    // the dialog, which drops challenges it won't show (ignored, Do not
    // disturb): those never get an ICE connection to this PC.
    void measureChallengePing(const Challenge& challenge);
    // Which of this client's games a player also has; answered by sharedGamesReceived.
    void requestSharedGames(quint64 toUserId);
    // This PC takes no challenges. Kept across reconnects and sent in HELLO.
    void setChallengesOff(bool off);
    bool challengesOff() const { return m_challengesOff; }
    // The server refuses challenges for us, and tells everyone, when they're off.
    bool challengeSettingsSupported() const { return m_challengeSettingsSupported; }
    // This PC takes no private messages, except replies to its own. Kept across
    // reconnects and sent in HELLO.
    void setPrivateMessagesOff(bool off);
    bool privateMessagesOff() const { return m_privateMessagesOff; }
    // The server refuses private messages for us, and tells everyone, when they're off.
    bool pmSettingsSupported() const { return m_pmSettingsSupported; }

    // Rooms
    void createRoom(const QString& name, const QString& romName, const QString& romMd5,
                    const QString& romRegion, int maxPlayers, int delay, int prediction,
                    int pacing, const QString& password = QString(), int maxPing = 0, bool wiredOnly = false);
    // pingMs is this client's ping to the host for a room with a maximum ping,
    // and pingMeasured whether it was measured (a measured 0 ms is a real
    // 0 ms); unmeasured, 0 means unknown. An estimate
    // never turns a join away: a server without ping checks compares pingMs
    // as sent, so it only gets a measured one.
    void joinRoom(quint64 roomId, const QString& password = QString(), int pingMs = 0,
                  bool pingMeasured = false);

    // Ping checks: the lobby lets two PCs measure each other over a probe-only
    // ICE agent at the moment they agree to play (a challenge, or a join to a
    // room with a maximum ping). Off with servers that don't offer them.
    bool pingCheckSupported() const { return m_pingCheckSupported; }
    // Measure the ping to a room's host before joining it. pingCheckFinished
    // follows unless cancelled: measured, or not (refused, timed out).
    bool startPingCheck(quint64 roomId, const QString& password, quint64 hostId, int maxPingMs);
    void cancelPingCheck();
    void leaveRoom();
    void startRoom();
    void updateRoomLiveReplay(bool enabled);
    // Host-only: whether the room's matches can take players mid-game. During a
    // match it needs ROOM_STATE "lateJoinSwitchable".
    void updateRoomLateJoin(bool enabled);
    // Host-only: who may join from now on. Players already seated stay.
    void updateRoomJoinLimits(int maxPing, bool wiredOnly);
    // Whether hosts may turn away PCs on Wi-Fi, and set a maximum ping. The
    // lobby's operator can turn either off, also while it runs
    // (joinLimitsAllowedChanged); a lobby that doesn't say allows both. A
    // limit that's off goes as unset in createRoom and updateRoomJoinLimits,
    // and rooms() shows it unset.
    bool wiredOnlyLimitAllowed() const { return m_wiredOnlyLimitAllowed; }
    bool maxPingLimitAllowed() const { return m_maxPingLimitAllowed; }
    // Host-only, waiting room: how many seats it has. The server won't go
    // below the players seated, and moves anyone in a seat that goes away.
    void updateRoomMaxPlayers(int maxPlayers);
    // Host-only, on servers whose ROOM_STATE says "renamable": the room's
    // name. The server cleans and filters it as at create; one it refuses
    // leaves the room as it was.
    void updateRoomName(const QString& name);
    // Host-only, waiting room: the save the next match starts from, as shown
    // to the room. The bytes themselves go to the players in the pre-match
    // manifest (setPrematchSaveData), never through the server.
    void updateRoomSaveData(bool enabled, const QString& label = QString(),
                            const QStringList& kinds = QStringList(), int bytes = 0,
                            const QString& hash = QString());
    // Host-only, waiting room: the game options of the next match, replacing
    // the room's list (empty turns them off), and the preset they make up
    // (empty id for none). The server refuses a bad list without a reply;
    // ROOM_STATE says what the room has.
    void updateRoomGameOptions(const QList<LobbyGameOption>& options, const LobbyGameOption& preset = {});
    // Host: the save the next pre-match manifest carries; nullopt starts blank.
    void setPrematchSaveData(std::optional<CoreNetplaySaveData> data) { m_prematchSaveData = std::move(data); }
    // Host: the game options the next pre-match manifest carries, resolved
    // against this ROM (CoreResolveGameOptions); empty for none. Set it right
    // before syncPrematchManifest, like the save. The manifest carries their
    // ids; every player, late joiner and live viewer stages them from it
    // (CoreGetNetplayGameOptions) and makes the patches from its own pack.
    void setPrematchGameOptions(CoreNetplayGameOptions options) { m_prematchGameOptions = std::move(options); }
    // Host: the game fixes the next pre-match manifest carries (GameFixes.hpp),
    // 0 for none. Set it right before syncPrematchManifest, like the save.
    // Every player, late joiner and live viewer stages them from it
    // (CoreGetNetplayGameFixes).
    void setPrematchGameFixes(uint32_t fixes) { m_prematchGameFixes = fixes; }
    // Host: leave custom GameShark codes out of the next pre-match manifest,
    // for a room that can't ask its players about them.
    void setPrematchLeaveOutCustomCodes(bool leaveOut) { m_prematchLeaveOutCustomCodes = leaveOut; }
    // Everyone else: the custom content this player accepted in the room.
    // A pre-match manifest with any other is refused.
    void setAcceptedContent(const QSet<QString>& accepted) { m_acceptedContent = accepted; }
    void kickFromRoom(quint64 userId);

    // Host-only: swap two seats (P1-P4) to re-order players before the match.
    // Server validates (host, waiting, valid slots) and rebroadcasts ROOM_STATE.
    void swapSeats(int slotA, int slotB);

    // Publish this player's resolved local input delay for the room seat display.
    void updateLocalFrameDelay(int delay, bool delayAuto);

    // Publish the host-controlled prediction window for the whole room.
    void updateRoomPrediction(int prediction, bool predictionAuto);

    // Ping probe over the already-selected ICE candidate pair. This measures
    // the same direct path that the rollback session will use.
    void requestPingProbe(quint64 targetUserId);

    // Most recent measured round-trip to this peer in milliseconds, or -1 if
    // there is none worth showing: a measurement counts while an ICE
    // connection to them is up, or for two minutes after it was taken.
    int measuredPingMs(quint64 userId) const;

    // What the ping to this user is likely to be while there's no measurement,
    // shown as an estimate; 0 when there's nothing to go on. In order: the
    // last ping measured to them (kept on disk), the lobby's learned table for
    // the two countries, the region table. The tables are adjusted for both
    // PCs' last mile where known and held within what both pings to the lobby
    // allow (LobbyPing::predictPingMs).
    int predictedPingMs(quint64 userId) const;

    // Worst measured RTT across every unordered pair in `roomUserIds`.
    // Host-local paths come from our probes; non-host paths are reported to
    // the host over ICE. `complete` is true only when every pair is known.
    int worstRoomPingMs(const QList<quint64>& roomUserIds, bool* complete = nullptr) const;
    // The ping between two seated players as this client knows it: its own
    // measurement when it's one of them, else what was reported to the host
    // (only the host hears those). 0 for two seats on one PC, -1 if unknown.
    int pairPingMs(quint64 first, quint64 second) const;

    // True when every remote in this match has negotiated a direct ICE path.
    // error describes unsupported clients or the first incomplete peer.
    bool allIcePeersConnected(const QList<LobbyMatchPeer>& peers, QString* error = nullptr) const;

    // The running GekkoNet match consumes the room's established libjuice
    // agents directly. While active, lobby/room cleanup must not destroy those
    // agents, and reconnect must be deferred because HELLO_OK reconfigures the
    // process-wide ICE context. Cleanup requested during the match is applied
    // when ownership is released after emulation stops.
    void setMatchTransportActive(bool active);
    bool matchTransportActive() const { return m_matchTransportActive; }

    // Quick match queue. The ROM (name + md5) scopes the search so the server
    // only pairs players queued for the same game; the name lets the matched
    // room resolve to a local ROM by name on both clients.
    void quickMatchJoin(const QString& romName, const QString& romMd5);
    void quickMatchCancel();

    // Match lifecycle reports back to server (called from emulation hookup).
    void reportMatchConnected(quint64 matchId, quint64 peerUserId);
    void reportMatchPunchFailed(quint64 matchId, quint64 peerUserId);
    void reportMatchFinished(quint64 matchId);

    // Broadcast (one player streams the live match's .krec up to the server).
    bool sendBroadcastBegin(quint64 matchId);
    void sendBroadcastData(quint64 matchId, const QByteArray& chunk, int liveFrame); // raw krec bytes (base64'd) + broadcaster's live frame
    // Compress and upload a savestate keyframe plus the first krec record
    // index to consume after restore. Split it so each message stays under the limit.
    // Starts background compression and a paced low-priority upload. Returns false
    // if another keyframe is already compressing/uploading.
    bool sendBroadcastKeyframe(quint64 matchId, const QByteArray& savestate, int frame);
    bool broadcastKeyframeUploadBusy() const;
    // How often to upload a keyframe, from the lobby's last MATCH_BEGIN.
    qint64 broadcastKeyframeIntervalMs() const { return m_broadcastKeyframeIntervalMs; }
    // Whether the lobby's last MATCH_BEGIN asked for keyframes on demand: none
    // on a timer, one each time broadcastKeyframeRequested fires. Sent back in
    // BROADCAST_BEGIN, so the lobby only asks broadcasters that said they can.
    bool broadcastKeyframeOnDemand() const { return m_broadcastKeyframeOnDemand; }
    void sendBroadcastEnd(quint64 matchId);

    // Spectate (pull a broadcast match's krec stream back down).
    void startSpectate(quint64 matchId);
    void stopSpectate(quint64 matchId);
    // Subscribed to that match, as far as this client knows.
    bool isSpectating(quint64 matchId) const { return m_spectateMatchIds.contains(matchId); }
    // Stages a SPECTATE_BEGIN manifest's cheats, save data and game options in
    // this process. Static: a viewer window applies its stream's manifest
    // without a lobby connection of its own. The game options are staged as
    // ids: they resolve against this client's pack when the game starts.
    static bool applySpectateManifest(const QByteArray& manifest);
    // Whether everything custom in a received manifest is among the content
    // this player accepted (CustomContent). Asked before the manifest is
    // applied or handed to a viewer window. romFile is this PC's ROM for the
    // match.
    enum class ManifestCheck { Accepted, NotAccepted, Unreadable };
    static ManifestCheck checkManifest(const QByteArray& manifest, const QString& romFile,
                                       const QSet<QString>& accepted);
    // The cheats and game options in a manifest, to ask about what's custom.
    static bool readManifestContent(const QByteArray& manifest, std::vector<CoreCheat>& cheats,
                                    CoreNetplayGameOptions& gameOptions);
    // The host's manifest, when the last syncPrematchManifest refused it for
    // content this player hasn't accepted. Empty otherwise.
    const QByteArray& refusedManifest() const { return m_refusedManifest; }

    // --- Late join (the lobby's MATCH_ADMIT_* hand-off) ---
    // Controller ports the match MATCH_BEGIN started emulates; 0 when that's
    // up to the highest occupied seat. Spare ports don't mean that someone can
    // join: the host can move players to them with late join off too.
    int matchSeats() const { return m_matchSeats; }
    // The pre-match settings this match was synced with.
    const QByteArray& prematchManifest() const { return m_prematchManifest; }
    // Host: add a waiting room member to the running match.
    void sendMatchAdmit(quint64 matchId, quint64 userId);
    // One step of the hand-off; frame, ok and reason ride on the steps that
    // carry them.
    void sendAdmitStep(quint64 matchId, quint64 admitId, const QString& step,
                       int frame = 0, bool ok = false, const QString& reason = QString());
    // Host → joiner: a compressed blob step ("manifest" or "state"), split
    // to fit the server's message size limit.
    void sendAdmitBlob(quint64 matchId, quint64 admitId, const QString& step, const QByteArray& raw);
    // Host: swap the controller ports of two seats in the running match. It
    // runs as a hand-off without a joiner (MATCH_RESEAT_BEGIN, then the cut
    // steps above).
    void sendMatchReseat(quint64 matchId, int slotA, int slotB);
    // Connect to a room member mid-match. Only adds an agent; the match's
    // established ones are left alone.
    void ensureIcePeer(quint64 userId);

    // Moderation. sendAdminAuth claims the moderator role with a password;
    // sendModAction issues a command once authenticated. action is one of
    // "kick"/"mute"/"timeout"/"ban"/"unban"/"unmute"/"list"; target is a
    // username (or an IP for unban/unmute); duration is "10m"/"1h"/"2d"/"".
    void sendAdminAuth(const QString& password);
    void sendModAction(const QString& action, const QString& target,
                       const QString& duration = QString(), const QString& reason = QString());
    void sendAdminLogout();
    bool isModerator() const { return m_isModerator; }
    // Users the server won't let a moderator act on. Only known while moderating.
    bool isModeratorUser(quint64 userId) const { return m_moderatorUsers.contains(userId); }

    // Legacy UDP-anchor compatibility API. ICE-capable rollback-lobby matches
    // do not call these; they remain for compatibility with older servers.
    quint16 localUdpPort() const;
    void releaseUdpAnchor();
    void reopenUdpAnchor();

    // n02-style shared transport: instead of releasing the anchor socket for
    // GekkoNet to rebind (a handoff with a whole family of races), lend the
    // live socket itself. Returns the native descriptor, or -1 if there is no
    // bound socket. While lent, this side stops READING (GekkoNet's thread
    // owns recvfrom — same reader discipline n02 uses between p2p_step and
    // p2p_modify_play_values); the port, and every peer's NAT mapping to it,
    // never change. reclaim is idempotent and safe to call whether or not a
    // lend happened.
    qintptr lendAnchorToMatch();
    void reclaimAnchorFromMatch();

    // Fire a burst of UDP punch packets from the anchor socket to each peer's
    // public endpoint. Call this *before* releaseUdpAnchor() so the punch goes
    // out from the same NAT mapping GekkoNet will inherit when it re-binds.
    // Peers silently drop these on their still-open anchor socket.
    void punchPeerEndpoints(const QList<LobbyMatchPeer>& peers);
    // `hostUserId` — not "whoever sits in seat 1" — decides who builds and
    // broadcasts the manifest. Seat order is cosmetic and reorderable; the
    // authority for ROM identity and cheat/gameshark sync metadata is the room's
    // actual host. Keying this off the seat let a reordered host hand sync
    // authority to another player, who would then sync everyone against *their*
    // cheat set (a desync/crash, not a clean error). romMd5 is the room's ROM:
    // the manifest's game option ids resolve against this client's pack for
    // it before the ack, so a player who can't resolve one refuses the match
    // with an error saying which. seats is every seat of the match, the ones
    // of several players on a PC included: each PC tells the host the pak of
    // each seat it plays (its own setting for that controller), and the
    // manifest carries them for every seat.
    bool syncPrematchManifest(const QList<LobbyMatchPeer>& seats, int localSlot,
                              quint64 hostUserId, const QString& romFile, const QString& romMd5, QString& error);
    // After syncPrematchManifest: the seats this PC plays (P1-P4) whose pak
    // the host didn't hear of in time, so the match has none there, and the
    // pak each would have had.
    const QList<QPair<int, CoreNetplayPak>>& prematchLatePaks() const { return m_prematchLatePaks; }

signals:
    void stateChanged(LobbyClient::ConnectionState newState);
    void helloFailed(const QString& reason);
    void connectError(const QString& humanMessage);

    void presenceFull();                       // full user list available via users()
    void userAdded(quint64 userId);
    void userRemoved(quint64 userId);
    void userUpdated(quint64 userId);

    void roomListChanged();
    void roomCreated(quint64 roomId);
    void roomCreateFailed(const QString& reason);
    void roomJoinOk(quint64 roomId);
    void roomJoinFailed(const QString& reason);
    void roomLeft(QString reason);
    void roomStateChanged(const QJsonObject& roomState);
    // wiredOnlyLimitAllowed or maxPingLimitAllowed changed.
    void joinLimitsAllowedChanged();
    // spectatorChatSupported changed while connected.
    void spectatorChatSupportedChanged();
    // gameRulesets changed: a new set from the lobby, or none with the
    // connection gone.
    void gameRulesetsChanged();
    // The lobby closes match matchId (scope "match") or the waiting room (scope
    // "room", matchId 0) in secondsLeft. rule is why: "matchIdle" (nobody had
    // input in the match) and "roomIdle" (nothing done in the room) hold unless
    // that changes; "matchMax" (the match ran as long as one may) holds anyway.
    // idleWarningCleared: it no longer does (matchId 0 if the lobby didn't
    // say). The closing itself is roomLeft with reason "idle".
    void idleWarning(const QString& scope, const QString& rule, quint64 roomId, quint64 matchId, int secondsLeft);
    void idleWarningCleared(const QString& scope, quint64 roomId, quint64 matchId);

    void chatMessageReceived(const LobbyClient::ChatMessage& msg);
    void chatHistoryReceived(const QString& channel, const QList<LobbyClient::ChatMessage>& msgs);
    // A private message went nowhere; reason is the server's CHAT_FAIL reason.
    void privateMessageFailed(quint64 toUserId, const QString& reason);

    void challengeSent(const LobbyClient::Challenge& challenge);
    void challengeIncoming(const LobbyClient::Challenge& challenge);
    // A challenge ended, or a send was refused (challengeId 0).
    void challengeEnded(quint64 challengeId, quint64 toUserId, const QString& result);
    // The lobby turned away a challenge to this PC; reason "busy": it was in a
    // match. It carries what CHALLENGE_INCOMING would have, without an id or a
    // deadline. Lobbies that don't keep a challenge log never send it.
    void challengeMissed(const LobbyClient::Challenge& challenge, const QString& reason);
    void sharedGamesReceived(quint64 toUserId, const QStringList& md5s);

    void pingProbeReply(quint64 targetUserId, const QString& endpoint);
    void pingProbeMeasured(quint64 targetUserId, int rttMs);
    // A measurement stopped counting (see measuredPingMs): show the estimate.
    void pingMeasurementExpired(quint64 userId);
    // predictedPingMs may have changed for everyone: the lobby's learned
    // table arrived, or this PC's own last mile, lobby round trip or country
    // changed.
    void pingPredictionsChanged();
    // A startPingCheck ended: pingMs to the host when measured, else -1.
    void pingCheckFinished(quint64 roomId, int pingMs, bool measured);
    // Emitted whenever libjuice advances a peer's ICE state. `connected` is
    // true only while a validated direct candidate pair is usable; `failed`
    // distinguishes an exhausted ICE attempt from one still in progress.
    void icePeerConnectionChanged(quint64 targetUserId, bool connected, bool failed);
    void icePeerConnectionAttemptChanged(quint64 targetUserId, int attempt, int maxAttempts);
    // The host received a fresh RTT for a path between two other players.
    void roomPingMeasurementsChanged();
    // A burst went unanswered and we're sending another. `attempt` is 1-based
    // and counts the one now in flight. Surfaced in the room so a slow punch
    // reads as progress rather than a hang.
    void pingProbeRetrying(quint64 targetUserId, int attempt, int maxAttempts);
    // Every attempt went unanswered — that peer is unreachable for now.
    void pingProbeFailed(quint64 targetUserId);
    // A series died, but the peer has answered before and this is the first
    // consecutive miss — almost always transient (their socket is lent to a
    // match, or they're mid-rebind after one). The UI should fall back to the
    // last measurement rather than declare unreachable; a second consecutive
    // miss emits pingProbeFailed instead.
    void pingProbeSoftFailed(quint64 targetUserId);

    void matchBegin(quint64 matchId, const QList<LobbyClient::LobbyMatchPeer>& peers);
    // Late join: a hand-off started (to the match's players and the joiner).
    // peers is the roster after the join, the joiner included.
    void matchAdmitBegin(quint64 matchId, quint64 admitId, int epoch, int seats, quint64 hostId,
                         const LobbyClient::LobbyMatchPeer& joiner,
                         const QList<LobbyClient::LobbyMatchPeer>& joiners,
                         const QList<LobbyClient::LobbyMatchPeer>& peers);
    void matchAdmitStep(quint64 matchId, quint64 admitId, quint64 fromUserId, const QString& step,
                        int frame, bool ok, const QString& reason);
    // A reassembled, decompressed blob step. zlib is the zlib stream raw came
    // in, already checked to inflate to raw, or empty when it came
    // uncompressed (the joiner's replay keeps the state compressed).
    void matchAdmitBlob(quint64 matchId, quint64 admitId, const QString& step, const QByteArray& raw,
                        const QByteArray& zlib);
    void matchAdmitFailed(quint64 matchId, quint64 userId, const QString& reason);
    // Port swap: a hand-off started to move slotA's player to slotB and
    // back. peers is the match's roster on its new ports; seats is the
    // ports every client emulates.
    void matchReseatBegin(quint64 matchId, quint64 admitId, int epoch, int seats, quint64 hostId,
                          int slotA, int slotB, const QList<LobbyClient::LobbyMatchPeer>& peers);
    void matchReseatFailed(quint64 matchId, const QString& reason);
    void matchPeerLeft(quint64 matchId, quint64 userId, int slot, const QString& reason);

    void quickMatchStatus(bool searching, int queueSize);
    void quickMatchRefused(const QString& reason);

    void localPlayersChanged();
    void localPlayerFailed(const QString& name, const QString& reason);

    // Spectate stream (server → spectator). data carries decoded krec bytes.
    void spectateBegan(quint64 matchId, const QByteArray& manifest);
    // offset is the logical byte position in this spectator's krec stream, or
    // -1 when talking to a legacy server that does not provide offsets.
    void spectateData(quint64 matchId, const QByteArray& data, int liveFrame, qint64 offset);
    // A reassembled savestate keyframe (still compressed) plus the first krec record
    // index to consume after restoring it.
    void spectateKeyframe(quint64 matchId, int frame, const QByteArray& savestate);
    void spectateEnded(quint64 matchId, const QString& reason);
    void spectateFailed(quint64 matchId, const QString& reason);
    // Authoritative audience size, sent to the broadcaster and active spectators.
    void broadcastViewerCount(quint64 matchId, int viewerCount);
    // Broadcaster with on-demand keyframes: a viewer is waiting to join and the
    // lobby's cached keyframe is too old, so capture and upload a new one.
    void broadcastKeyframeRequested(quint64 matchId);

    // Moderation (server → client).
    void adminAuthResult(bool ok, const QString& nameOrReason); // ok => moderator granted, name; else reason
    void modNotice(const QString& severity, const QString& text); // system notice ("info"/"warn"/"error")
    void modListReceived(const QJsonArray& bans, const QJsonArray& mutes); // reply to "list"
    void adminLoggedOut();
    // A kick, mute, timeout or ban took effect. ip is what undoing it takes.
    void modResult(const QString& action, const QString& target, const QString& ip, qint64 untilMs);
    void modTargetInfo(const QString& target, const QStringList& others, bool moderator); // reply to "inspect"
    void moderatorsChanged();

private slots:
    void onWsConnected();
    void onWsDisconnected();
    void onWsTextMessageReceived(const QString& msg);
    void onWsErrorOccurred();
    void onWsBytesWritten(qint64 bytes);
    void onKeyframeCompressionFinished();

    void onUdpReadyRead();
    void onUdpKeepaliveTimer();
    void onHeartbeatTimer();

private:
    void setState(ConnectionState s);
    qint64 sendEnvelope(const QString& type, const QJsonObject& data = {}, const QString& id = {});
    void pumpBroadcastKeyframeUpload();
    void resetBroadcastKeyframeUpload(quint64 matchId = 0);
    void handleEnvelope(const QJsonObject& env);

    // Specific message handlers
    void handleHelloOk(const QJsonObject& data);
    void handleHelloFail(const QJsonObject& data);
    // JOIN_LIMITS_ALLOWED: the operator changed which join limits hosts may set.
    void handleJoinLimitsAllowed(const QJsonObject& data);
    void setJoinLimitsAllowed(bool wiredOnly, bool maxPing);
    // SPECTATOR_CHAT_FOR_PLAYERS: the operator turned spectatorChatSupported
    // off or on.
    void handleSpectatorChatForPlayers(const QJsonObject& data);
    // GAME_RULESETS: the lobby's rulesets, the whole set.
    void handleGameRulesets(const QJsonObject& data);
    void setGameRulesets(const QByteArray& rulesets);
    // IDLE_WARNING / IDLE_WARNING_CLEARED (idleCloseSupported).
    void handleIdleWarning(const QJsonObject& data);
    void handleIdleWarningCleared(const QJsonObject& data);
    void handleHeartbeatAck(const QString& envelopeId);
    void handlePresenceFull(const QJsonObject& data);
    void handlePresenceDelta(const QJsonObject& data);
    void handleRoomList(const QJsonObject& data);
    void handleRoomCreated(const QJsonObject& data);
    void handleRoomCreateFail(const QJsonObject& data);
    void handleRoomState(const QJsonObject& data);
    void handleRoomJoinOk(const QJsonObject& data);
    void handleRoomJoinFail(const QJsonObject& data);
    void handleRoomLeft(const QJsonObject& data);
    void handleChatMsg(const QJsonObject& data);
    void handleChatHistoryReply(const QJsonObject& data);
    void handleChatFail(const QJsonObject& data);
    void handleChallengeSent(const QJsonObject& data);
    void handleChallengeIncoming(const QJsonObject& data);
    void handleChallengeResult(const QJsonObject& data);
    void handleChallengeMissed(const QJsonObject& data);
    void handleChallengeGamesReply(const QJsonObject& data);
    void handlePingProbeReply(const QJsonObject& data);
    void handleMatchBegin(const QJsonObject& data);
    void handlePingProbeIncoming(const QJsonObject& data);
    void handleIceSignal(const QJsonObject& data);
    void reconcileIcePeers(const QJsonObject& roomState);
    void removeIcePeer(quint64 userId);
    bool iceAgentInUseByMatch(quint64 userId) const;
    void resetIceMesh();
    void resetIceTransport();
    bool restartIcePeer(quint64 userId, quint32 generation,
                        const QString& reason, bool notifyPeer);
    void flushIceEvents();
    void sendIcePing(quint64 userId, quint64 nonce);
    // Starts an ICE ping series to a connected peer; false if one is in flight.
    bool startIcePingSeries(quint64 peerId);
    // Keeps a measurement under sampleId and announces it.
    void recordPingSample(quint64 sampleId, int rttMs, bool fromProbe);
    void checkMeasurementExpiry();
    void sendRoomPingReport(quint64 targetUserId, int rttMs);

    // Ping predictions (predictedPingMs). PING_TABLE: the lobby's learned table.
    void handlePingTable(const QJsonObject& data);
    // A real measurement to a peer: remembered on disk for everyone on that PC,
    // and gathered for a PING_REPORT to a lobby that learns from them.
    void notePeerMeasurement(quint64 sampleId, int rttMs);
    // Sends the PING_REPORTs whose few samples are in (or whose wait is over).
    void flushPingReports();
    void savePingMemory();

    // Probe-only ICE agents for ping checks (see pingCheckSupported). Keyed by
    // the id signals go to; never room members, never a match's transport.
    void handlePingCheckReply(const QJsonObject& data, const QString& envelopeId);
    void handlePingCheckIncoming(const QJsonObject& data);
    void handlePingCheckEnd(const QJsonObject& data);
    void handleProbeIceSignal(const QJsonObject& data);
    // active: this PC pings them (a join check's host only answers).
    void startProbePeer(quint64 peerId, quint64 displayId, qint64 expiresInMs,
                        quint64 challengeId, bool active, const QString& reason);
    void removeProbePeer(quint64 peerId, const QString& reason);
    // The room mesh is taking this user (or their connection) over.
    void dropProbePeerForMesh(quint64 userId);
    bool restartProbePeer(quint64 peerId, quint32 generation, const QString& reason, bool notifyPeer);
    void serviceProbePeers();
    void finishPingCheck(int pingMs, bool measured, const QString& reason);
    // Start a probe series to `endpoint`. Shared by the reply and incoming
    // paths. No-op if a probe to that peer is already in flight.
    void sendProbeTo(quint64 userId, const QString& endpoint);
    // Emit one burst of identical PROBE packets for an existing series.
    void sendProbeBurst(const QHostAddress& addr, quint16 port, quint64 nonce);
    // A probe series ran out of attempts. Routes to pingProbeFailed or
    // pingProbeSoftFailed based on the peer's consecutive-miss streak.
    void noteProbeSeriesFailed(quint64 userId);
    // Drop every in-flight series without emitting failure signals — for the
    // moments we stop probing for our own reasons (socket lent to a match),
    // where an aged-out series says nothing about the peer.
    void cancelPendingProbes(const QString& reason);

    // Opt-in on-disk trace of the probe and ICE pipelines, for diagnosing peer
    // connections that never resolve. Off unless PingDiagnostics is set;
    // read once at connect time so toggling it mid-session does nothing until
    // the next lobby connect. One file per connection, in RMG-K's Logs folder.
    void startPingDiagnosticLog();
    void stopPingDiagnosticLog(const QString& reason);
    void writePingDiagnostic(const QString& event, const QString& details = QString());
    QString pingUserLabel(quint64 userId) const;
    void handleMatchPeerLeft(const QJsonObject& data);
    void handleMatchAdmitBegin(const QJsonObject& data);
    void handleMatchAdmitSignal(const QJsonObject& data);
    void handleMatchAdmitFail(const QJsonObject& data);
    void handleMatchReseatBegin(const QJsonObject& data);
    void handleMatchReseatFail(const QJsonObject& data);
    void handleQuickMatchStatus(const QJsonObject& data);
    void handleLocalPlayerAdded(const QJsonObject& data);
    void handleLocalPlayerRemoved(const QJsonObject& data);
    void handleLocalPlayerFail(const QJsonObject& data);
    void handleSpectateBegin(const QJsonObject& data);
    void handleSpectateData(const QJsonObject& data);
    void handleSpectateKeyframe(const QJsonObject& data);
    void handleSpectateEnd(const QJsonObject& data);
    void handleSpectateFail(const QJsonObject& data);
    void handleBroadcastViewerCount(const QJsonObject& data);
    void handleBroadcastKeyframeRequest(const QJsonObject& data);
    void handleAdminAuthOk(const QJsonObject& data);
    void handleAdminAuthFail(const QJsonObject& data);
    void handleModNotice(const QJsonObject& data);
    void handleModList(const QJsonObject& data);
    void handleAdminLoggedOut();
    void handleModResult(const QJsonObject& data);
    void handleModTargetInfo(const QJsonObject& data);
    void handleModPeers(const QJsonObject& data);

    void initiateUdpAnchor();
    // Stop Windows from failing receives with WSAECONNRESET when a peer's port
    // becomes unreachable (see the definition). No-op elsewhere.
    void disableUdpConnReset();
    void sendUdpRegister();
    void sendUdpKeepalive();
    // Walks m_pendingProbes and re-bursts anything that's due. Runs on a short
    // fixed tick rather than a timer per probe.
    void onProbeRetryTimer();

    static LobbyUser parsePresenceUser(const QJsonObject& obj);

    ConnectionState m_state = ConnectionState::Disconnected;

    QWebSocket* m_ws = nullptr;
    QUdpSocket* m_udp = nullptr;

    QTimer* m_heartbeatTimer = nullptr;
    QTimer* m_udpKeepaliveTimer = nullptr;
    QTimer* m_probeRetryTimer = nullptr;
    QTimer* m_iceTimer = nullptr;
    // Retries the pinned anchor port while GekkoNet's teardown still holds it
    // (see initiateUdpAnchor). 0 deadline = no retry window active.
    QTimer* m_anchorRetryTimer = nullptr;
    qint64  m_anchorRetryDeadlineMs = 0;
    bool m_inPrematchSync = false;

    // Exact host manifest from the successful player sync, reused by live replay.
    QByteArray m_prematchManifest;
    std::optional<CoreNetplaySaveData> m_prematchSaveData;
    CoreNetplayGameOptions m_prematchGameOptions;
    uint32_t m_prematchGameFixes = 0;
    bool m_prematchLeaveOutCustomCodes = false;
    QSet<QString> m_acceptedContent;
    QByteArray m_refusedManifest;
    int m_matchSeats = 0;
    bool m_matchUnplugsPorts = false;
    QList<QPair<int, CoreNetplayPak>> m_prematchLatePaks;

    bool m_socialSupported = false;
    bool m_pingCheckSupported = false;
    bool m_spectatorChatSupported = false;
    bool m_viewerListSupported = false;
    // HELLO_OK said the lobby sends GAME_RULESETS, and the last one's data.
    bool m_gameRulesetsSupported = false;
    QByteArray m_gameRulesets;
    bool m_idleCloseSupported = false;
    bool m_challengeSettingsSupported = false;
    bool m_challengesOff = false;
    bool m_pmSettingsSupported = false;
    bool m_privateMessagesOff = false;
    // See wiredOnlyLimitAllowed; both again with every new connection.
    bool m_wiredOnlyLimitAllowed = true;
    bool m_maxPingLimitAllowed = true;
    QString m_connection; // what HELLO reported: "lan", "wifi" or empty
    bool m_localPlayersSupported = false;
    QList<LocalPlayer> m_localPlayers;
    QHash<QString, int> m_pendingLocalControllers; // asked for, by name, until the server answers
    QHash<quint64, quint64> m_seatPeers;           // seated user -> their connection
    // The late join this client is being added by, and the host who sends its
    // blobs (0 when there is none). Blob chunks for anything else are dropped
    // before they are buffered.
    quint64 m_admitJoinId = 0;
    quint64 m_admitJoinHostId = 0;
    // Chunks of the blob step being received.
    quint64 m_admitBlobId = 0;
    QString m_admitBlobStep;
    QList<QByteArray> m_admitBlobParts;

    // The matches startSpectate() asked to watch: the main window's and any
    // viewer windows'. Keyframe chunks for any other match are dropped before
    // they are buffered.
    QSet<quint64> m_spectateMatchIds;
    // Incoming spectate keyframe reassembly (chunked SPECTATE_KEYFRAME
    // messages), one per watched match: two streams' chunks can interleave.
    struct KeyframeAssembly
    {
        int frame = -1;
        int count = 0;
        int got = 0;
        QByteArray buf;
        QList<bool> chunkSeen;
    };
    QHash<quint64, KeyframeAssembly> m_kfRecv;

    // Outbound priority/backpressure state. Ordinary control/chat/replay messages
    // are sent immediately. A keyframe contributes at most one small WebSocket
    // message at a time and only while the socket has no earlier bytes pending.
    QFutureWatcher<QByteArray>* m_kfCompressWatcher = nullptr;
    bool       m_kfCompressing = false;
    quint64    m_kfCompressMatchId = 0;
    int        m_kfCompressFrame = -1;
    int        m_kfCompressRawBytes = 0;
    bool       m_kfUploadActive = false;
    quint64    m_kfUploadMatchId = 0;
    int        m_kfUploadFrame = -1;
    int        m_kfUploadChunk = 0;
    int        m_kfUploadChunkCount = 0;
    QByteArray m_kfUploadData;

    // Pending HELLO context
    QString m_pendingUsername;
    QStringList m_pendingRomHashes;
    QString m_pendingLocalIp;
    QString m_udpAnchorHost;
    quint16 m_udpAnchorPort = 6364;

    // Our own UDP port, pinned on the first successful bind and reused for
    // every rebind afterwards. Peers and the server cache us as ip:port, so a
    // port that changes when a match starts and stops silently invalidates
    // every cached endpoint and every NAT mapping we've opened. n02's p2p core
    // does the same thing (p2p_core.cpp captures get_port() once, then always
    // re-initializes on that port), and releaseUdpAnchor already aborts rather
    // than closes specifically so GekkoNet can retake this exact port.
    // 0 means "not yet bound".
    quint16 m_anchorLocalPort = 0;

    // Session state
    quint64 m_selfUserId = 0;
    QString m_observedIp;
    QString m_region;
    bool    m_isModerator = false; // set once ADMIN_AUTH_OK is received
    QSet<quint64> m_moderatorUsers; // from MOD_PEERS, while moderating
    qint64  m_broadcastKeyframeIntervalMs = 30'000;
    bool    m_broadcastKeyframeOnDemand = false;
    quint64 m_currentIceRoomId = 0;
    quint64 m_currentIceHostUserId = 0;
    QSet<quint64> m_icePeerIds;
    QHash<quint64, int> m_lastIceStates;
    // Every restart replaces both libjuice agents for this pair. Generations
    // scope trickled signals so candidates delayed from an old WebSocket
    // session cannot be applied to the fresh credentials and UDP socket.
    QHash<quint64, quint32> m_iceGenerations;
    QHash<quint64, int> m_iceRestartAttempts;
    bool m_matchTransportActive = false;
    // Room members waiting beside the running match.
    QSet<quint64> m_iceOutsideMatch;
    bool m_deferredIceMeshReset = false;
    bool m_deferredIceTransportReset = false;
    // Host-only matrix for non-host paths. To avoid duplicate reports, only
    // the lower user id measures/reports each unordered pair.
    QHash<quint64, QHash<quint64, int>> m_roomPeerPings;

    // Ping diagnostics (see startPingDiagnosticLog).
    QFile*  m_pingDiagnosticFile    = nullptr;
    qint64  m_pingDiagnosticStartMs = 0;

    // Datagrams read since the counter was last reset. Only consulted by the
    // match-end drain, to record how much had queued up while nobody read.
    int m_drainedDatagrams = 0;

    // True while GekkoNet borrows the anchor socket (see lendAnchorToMatch):
    // suppresses our reads and probe sends without touching the socket.
    bool m_anchorLent = false;

    // Away detection: last app-wide input, and whether the last heartbeat
    // reported us away (so the first input after can snap us back immediately
    // instead of waiting out the heartbeat interval).
    qint64  m_lastActivityMs = 0;
    bool    m_reportedAway   = false;

    // The lobby round trip, HEARTBEAT to HEARTBEAT_ACK (matched by envelope
    // id), smoothed, and sent as the next HEARTBEAT's pingToServer. 0 until
    // the first ACK.
    QHash<QString, qint64> m_heartbeatSentMs; // monotonic
    quint32 m_heartbeatSeq = 0;
    int     m_serverRttMs = 0;
    // The one predictions use. It follows m_serverRttMs in steps, each with a
    // pingPredictionsChanged, so every view shows the same prediction.
    int     m_predictionServerRttMs = 0;

    QHash<quint64, LobbyUser> m_users;
    QHash<quint64, LobbyRoomSummary> m_rooms;

    // ICE ping series in flight, one per peer, every attempt under its own nonce.
    LobbyPing::ProbeSeries m_iceProbes;

    // Legacy UDP-anchor probes in flight, keyed by nonce. Each entry maps a
    // sent probe back to the target user and the wall-clock send time so
    // we can compute RTT when PROBE_REPLY comes back.
    struct ProbeInFlight
    {
        quint64 targetUserId = 0;
        qint64  sendMs       = 0;  // first burst — for age/timeout accounting only
        // Second target for the same series: the peer's learned route when it
        // differs from the advertised endpoint. Both are burst each attempt;
        // whichever one works produces the reply.
        QString altEndpoint;
        // Start of the most recent burst, and what RTT is measured from. Using
        // the first burst instead would add the retry delay to the reading and
        // report ~690 ms for a 90 ms peer answered on attempt 3, which then
        // feeds the Auto frame delay. Retries only fire when a burst went
        // unanswered, so a reply belongs to the latest burst unless the true
        // RTT exceeds PROBE_RETRY_INTERVAL_MS — in which case this
        // under-reports, bounded by that interval.
        qint64  attemptSendMs = 0;
        QString endpoint;          // kept so a retry can resend without re-asking the server
        int     attempt       = 1; // 1-based; attempt PROBE_ATTEMPTS is the last
        qint64  nextAttemptMs = 0;
    };
    QHash<quint64, ProbeInFlight> m_pendingProbes;

    // Consecutive exhausted probe series per peer, reset by any successful
    // reply and when a match borrows the socket. A single miss on a peer
    // we've measured before shows as a soft failure (the seat keeps its
    // number); the streak has to reach 2 before the UI says unreachable.
    QHash<quint64, int> m_probeFailStreak;

    // The address a peer's packets *actually* arrive from, learned from inbound
    // PROBE/PROBE_REPLY traffic — n02-style reply-to-observed-source, kept.
    // For a peer whose NAT assigns a different outgoing port per destination
    // (CGNAT/symmetric), the server-advertised endpoint only works for talking
    // to the server; the source their packets reach us from is the only route
    // our own packets can take back. Refreshed on every inbound probe packet;
    // consulted by probes and spliced over the advertised endpoint at match
    // start when fresh.
    struct LearnedRoute
    {
        QString endpoint;
        qint64  lastSeenMs = 0;
    };
    QHash<quint64, LearnedRoute> m_learnedRoutes;
    // Record `sender:port` as userId's proven route (no-op on self/zero id).
    void learnRoute(quint64 userId, const QHostAddress& sender, quint16 senderPort);
    // The learned endpoint if seen recently enough to trust, else empty.
    QString freshLearnedRoute(quint64 userId) const;
    // Nonces we've already measured. A burst draws one echo per packet that
    // arrives, so 9 of 10 replies are duplicates of a nonce we just erased —
    // without this they'd all log as REPLY_UNMATCHED and bury the real ones.
    QSet<quint64> m_recentlyMatchedNonces;

    // Last measured round-trip per peer. Survives between measurements so the
    // UI has a value to render while the next probe is in flight; when it
    // stops counting is measuredPingMs's business.
    struct MeasuredPing
    {
        int ms = 0;
        qint64 atMs = 0;              // monotonic
        bool fromProbe = false;       // over a ping check's agent, not the room's
        bool expiryAnnounced = false; // pingMeasurementExpired went out
    };
    QHash<quint64, MeasuredPing> m_measuredPing;
    qint64 m_nextExpiryCheckMs = 0;

    struct ProbePeer
    {
        quint64 displayId = 0;  // whose ping its samples are: the id this PC knows them by
        qint64 expiresAtMs = 0; // monotonic
        quint32 generation = 0; // its own numbering, apart from the mesh's
        int restarts = 0;
        int lastState = -1;
        bool active = true;     // this PC pings them
        int seriesStarted = 0;
        qint64 nextProbeMs = 0; // 0 until connected
        QSet<quint64> challengeIds; // open challenges keeping it
    };
    QHash<quint64, ProbePeer> m_probePeers;
    // The last generation of a probe agent per peer, kept after it goes: the
    // other PC may still hold its side (the lobby reuses a pair's grant), so
    // a new agent starts one past it and their side rebuilds on its signals.
    QHash<quint64, quint32> m_probeGenerations;

    // The join's ping check (startPingCheck); roomId 0 when there's none.
    struct PingCheck
    {
        quint64 roomId = 0;
        quint64 hostId = 0;
        quint64 peerId = 0;     // from PING_CHECK_REPLY
        int maxPingMs = 0;
        QString requestId;
        qint64 deadlineMs = 0;  // monotonic
        QList<int> samples;
    };
    PingCheck m_pingCheck;
    quint32 m_pingCheckSeq = 0;

    // The lobby's learned table (PING_TABLE), by LobbyPing::pingTableKey of
    // the two buckets. Empty with a lobby that doesn't send one.
    struct PingTableCell
    {
        int ms = 0;
        int backboneMs = -1; // -1: unknown
    };
    std::unordered_map<std::string, PingTableCell> m_pingTable;
    // HELLO_OK said the lobby takes PING_REPORTs.
    bool m_pingReportsSupported = false;
    // A PING_REPORT per peer at most every 10 minutes, carrying the lowest of
    // the first few samples after the last one.
    struct PingReport
    {
        qint64 sentAtMs = -1;     // monotonic; -1 before the first
        qint64 firstSampleMs = 0; // monotonic, of the samples gathered so far
        int samples = 0;
        int bestMs = 0;
    };
    QHash<quint64, PingReport> m_pingReports;
    // The last ping measured to each player, on disk across sessions; saved a
    // minute after a change, and on disconnect.
    LobbyPingMemory m_pingMemory;
    QTimer* m_pingMemorySaveTimer = nullptr;
    // Peers measured on this connection: their later samples are smoothed
    // into the remembered value rather than replacing it.
    QSet<quint64> m_rememberedPeers;
    // This PC's last mile, probed when the lobby lists STUN endpoints.
    LobbyLastMile* m_lastMile = nullptr;
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // LOBBYCLIENT_HPP
