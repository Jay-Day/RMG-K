/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 */
#ifndef ROLLBACKLOBBYDIALOG_HPP
#define ROLLBACKLOBBYDIALOG_HPP

#ifdef NETPLAY

#include "CustomContent.hpp"
#include "LobbyChallengeTray.hpp"
#include "LobbyClient.hpp"
#include "LobbyTheme.hpp"
#include "LagStats.hpp"
#include "NetplaySaveDialogs.hpp"
#include "UserInterface/StreamViewer/StreamViewerProtocol.hpp"

#include <QDialog>
#include <QHash>
#include <QList>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QByteArray>
#include <QMutex>
#include <QPoint>
#include <QPixmap>
#include <QVariant>

#include <RMG-Core/RomSettings.hpp>
#include <RMG-Core/rmgk_gekko.hpp> // LobbyRemotePeer (late join rosters)

#include <vector>

class QBoxLayout;
class QFrame;
class QLabel;
class QLayout;
class QTimer;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;
class QTextEdit;
class QLineEdit;
class QVBoxLayout;
class QHBoxLayout;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QTabBar;
class QComboBox;
class QButtonGroup;
class QCheckBox;

namespace UserInterface
{
class StreamViewerHost;

namespace Dialog
{

class CartridgeTile;
class ChatTabBar;
class ChatView;
class ChipToggle;
class CountryFlag;
class CustomContentDialog;
class DelayControl;
class DropPanel;
class ElidedLabel;
class FrameStepper;
class GameBadge;
class GameSettingsDialog;
class IconBadge;
class IconButton;
class IconLabel;
class LedDot;
class LiveGallery;
class LobbyBand;
class GameSettingsCombo;
class LobbyButton;
class LobbyCard;
class LobbyMenu;
class MentionPopup;
class ModerationDialog;
class PanelLayout;
class PortCard;
class PrivateChats;
class RoomsColumn;
struct BrowseGameSettings;
struct GameSettingsCatalog;
class RoomPopout;
class RoomWindow;
class RoomActionBar;
class RoomSummary;
class SignalBars;
class Spinner;
class StatusTag;
class ToggleSwitch;
class UndoToast;
class UserAvatar;
class WatchTracker;

// Top-level rollback lobby UI. Owns a LobbyClient and renders presence /
// rooms / chat. Modeless — opened from the main window menu.
//
// Visual approach: its own charcoal or cream theme, picked from the application
// palette (see LobbyTheme.hpp). Running matches share the window with the open
// rooms, and a room opens as a window of its own over them.
class RollbackLobbyDialog : public QDialog
{
    Q_OBJECT

public:
    explicit RollbackLobbyDialog(QWidget* parent = nullptr);
    ~RollbackLobbyDialog() override;

    // MainWindow refreshes this on every open so the Create Room dropdown
    // reflects the user's latest ROM library.
    void setRomLibrary(const QMap<QString, CoreRomSettings>& roms);
    // MainWindow's Settings action: the account menu's follows it.
    void setSettingsAction(const QAction* action) { m_settingsAction = action; }
    // Its Input Settings action: the gear under Add local player follows it.
    void setInputSettingsAction(const QAction* action) { m_inputSettingsAction = action; }

    // MainWindow calls these from its existing emulation-thread signal slots
    // so the lobby server stays in sync with the actual game lifecycle.
    void notifyEmulationStarted();
    void notifyEmulationFinished();
    // The cheats dialog closed: a host's room hears about its custom codes.
    void cheatsChanged();
    void refreshViewerOverlays();

    // Sends a room-channel chat message — used by the in-game chat overlay so
    // typed messages reach the room while a match is running.
    void sendRoomChat(const QString& message);

    // Sends a chat line to a live replay's chat: its viewers and, on a server that
    // shares it, the match's players. No-op unless watching, or playing a match
    // being broadcast.
    void sendSpectatorChat(const QString& message);

    // MainWindow calls this when a spectate playback session ends (emulation
    // stopped) so the server can drop us from the broadcast. Idempotent.
    void stopSpectating();

    // How the main window's live replay is doing and whether it's muted, for
    // the Watching strip.
    void setMainStreamState(StreamViewer::State state);
    void setMainStreamMuted(bool muted);

    // A game of this PC's own is starting (a lobby match, a direct or a
    // Kaillera session): the viewer windows close, since an emulator running
    // behind a rollback match costs it frames. Says so in the chat.
    void ownGameStarting();

    // Lag stats for the running rollback match (or the last one), built from
    // our own numbers and the other players' reports. /lagstat in the in-game
    // chat shows this on the overlay and adds it to the room chat.
    LagReport lagReport(bool wholeMatch) const;
    // Adds the report to a chat for this player only (the room chat by default).
    void appendLagReport(const LagReport& report, const QString& channel = QString());
    void showLagStats();

    // The account menu's Layout: the panels as cards with gaps around them, or
    // docked edge to edge with rules between them (the default). Takes effect
    // straight away and is kept for next time.
    Q_INVOKABLE void setDockedLayout(bool docked);
    bool dockedLayout() const { return m_docked; }

signals:
    // Fired when the server has issued MATCH_BEGIN. Each entry in remotePeers
    // is pre-formatted as "<slot>,<ip>,<port>" — matches the LOBBY| address
    // peer-entry format consumed by CoreStartEmulation. romFile is the local
    // ROM path resolved by MD5 (not by name) so ROMs absent from the database
    // — where name matching fails — still launch; gameName is for display only.
    void matchReady(QString gameName, QString romFile, QStringList remotePeers,
                    int localPort, int localPlayer,
                    int frameDelay, int predictionWindow);

    // Fired when the user clicks "Close Game" mid-match or when a peer drops.
    void closeMatchRequested();

    // MainWindow opens its Settings, over the lobby.
    void settingsRequested();

    // The same for its Input Settings, on a player's tab (0 for Player 1's).
    // They have closed when this returns.
    void inputSettingsRequested(int player);

    // Bring the game forward on match start and when Back to Game is clicked.
    void gameWindowRequested();

    // Non-modal in-game warning: lobby-backed services (including chat) are
    // offline, but the established peer-to-peer match transport is intact.
    void matchServerConnectionLost(QString message);

    // Fired for every *remote* room-channel chat message (own messages are
    // filtered out — the overlay echoes those locally). MainWindow routes this
    // to the in-game chat overlay.
    void roomChatReceived(QString nickname, QString message);

    // Chat from viewers of the live replay being watched (own lines included —
    // the server echoes them). MainWindow routes this to the in-game overlay.
    void spectatorChatReceived(QString nickname, QString message);

    // Spectating: ask MainWindow to launch a streaming-playback session for a
    // broadcast match, feed it krec bytes as they arrive, and tear it down.
    // romPath is the local ROM matching the match's MD5 (empty when unknown).
    void spectateLaunch(quint64 matchId, QString gameName, QString romPath);
    void spectateStreamData(QByteArray bytes, int liveFrame, qint64 offset);
    // A savestate keyframe (raw bytes) plus the first krec record index to consume
    // after restoring it, so catch-up is bounded regardless of match length.
    void spectateStreamKeyframe(int frame, QByteArray savestate);
    void spectateStreamClosed(QString reason);
    // Persistent OSD audience badge.
    void liveReplayViewerCountChanged(int viewerCount);
    void liveReplayViewerCountCleared();
    // The Watching strip's main-window entry: its speaker, and a click on it.
    void mainStreamMuteToggleRequested();
    void mainStreamWindowRequested();

    // Late join notices for the running game: a line in the OSD message
    // stack, the centered banner shown while the game holds for a joiner
    // (empty hides it), and a refresh of the port labels from
    // recording_player_names for a match emulating `seats` ports.
    void overlayMessage(QString message);
    void overlayCenterMessage(QString message);
    // Who the running match is waiting for (empty: nobody).
    void matchNoticeChanged(QString text);
    void portLabelsChanged();

protected:
    void showEvent(QShowEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    // Escape closes the challenge log, then returns from the room to the lobby, before it
    // closes the lobby.
    void keyPressEvent(QKeyEvent* event) override;
    // Clears the players-list selection when the user clicks empty space in it,
    // so a highlighted name can be dismissed by clicking off it.
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void onClientStateChanged(LobbyClient::ConnectionState s);
    void onHelloFailed(const QString& reason);
    void onConnectError(const QString& msg);

    void onPresenceFull();
    void onUserAdded(quint64 userId);
    void onUserRemoved(quint64 userId);
    void onUserUpdated(quint64 userId);

    void onRoomListChanged();
    void onCreateRoomClicked();
    void onRoomJoinRequested(quint64 roomId);
    void onMatchWatchRequested(quint64 roomId); // spectate a broadcast match
    void onMatchWatchInWindowRequested(quint64 roomId); // ...in a viewer window of its own
    void onRoomCreateRequested();
    void onRoomCreated(quint64 roomId);
    void onRoomCreateFailed(const QString& reason);
    void onRoomJoinOk(quint64 roomId);
    void onRoomJoinFailed(const QString& reason);
    void onRoomLeft(const QString& reason);
    void onRoomStateChanged(const QJsonObject& roomState);

    void onQuickMatchClicked();
    void onQuickMatchStatusChanged(bool searching, int queueSize);

    void onLeaveRoomClicked();
    void onDropGameClicked();
    void onStartGameClicked();

    void onMatchPeerLeft(quint64 matchId, quint64 userId, int slot, const QString& reason);
    void onMatchAdmitBegin(quint64 matchId, quint64 admitId, int epoch, int seats, quint64 hostId,
                           const LobbyClient::LobbyMatchPeer& joiner,
                           const QList<LobbyClient::LobbyMatchPeer>& joiners,
                           const QList<LobbyClient::LobbyMatchPeer>& peers);
    void onMatchAdmitStep(quint64 matchId, quint64 admitId, quint64 fromUserId, const QString& step,
                          int frame, bool ok, const QString& reason);
    void onMatchAdmitBlob(quint64 matchId, quint64 admitId, const QString& step, const QByteArray& raw,
                          const QByteArray& zlib);
    void onMatchAdmitFailed(quint64 matchId, quint64 userId, const QString& reason);
    void onMatchReseatBegin(quint64 matchId, quint64 admitId, int epoch, int seats, quint64 hostId,
                            int slotA, int slotB, const QList<LobbyClient::LobbyMatchPeer>& peers);
    void onMatchReseatFailed(quint64 matchId, const QString& reason);
    void onLateJoinTick();

    // Broadcaster: drain staged krec bytes to the WebSocket.
    void onBroadcastDrainTick();

    // Spectator: server stream callbacks.
    void onSpectateBegan(quint64 matchId, const QByteArray& manifest);
    void onSpectateData(quint64 matchId, const QByteArray& bytes, int liveFrame, qint64 offset);
    void onSpectateKeyframe(quint64 matchId, int frame, const QByteArray& savestate);
    void onSpectateEnded(quint64 matchId, const QString& reason);
    void onSpectateFailed(quint64 matchId, const QString& reason);
    void onBroadcastViewerCount(quint64 matchId, int viewerCount);

    void onChatSendClicked();
    void onChatMessageReceived(const LobbyClient::ChatMessage& msg);
    void onMatchBegin(quint64 matchId, const QList<LobbyClient::LobbyMatchPeer>& peers);

    // Moderation (server → client) responses.
    void onAdminAuthResult(bool ok, const QString& nameOrReason);
    void onModNotice(const QString& severity, const QString& text);
    void onModListReceived(const QJsonArray& bans, const QJsonArray& mutes);

    // Periodic probe driver: while in a room, requests a fresh ping
    // measurement from each seated peer (skipping self). Cadence is set
    // by m_pingProbeTimer's interval.
    void onPingProbeTick();

    // Punch progress for a seated peer, so a slow or failing NAT punch is
    // visible in the room rather than looking like a stalled Start button.
    void onIcePeerConnectionChanged(quint64 userId, bool connected, bool failed);
    void onIcePeerConnectionAttemptChanged(quint64 userId, int attempt, int maxAttempts);
    void onRoomPingMeasurementsChanged();
    void onPingProbeRetrying(quint64 userId, int attempt, int maxAttempts);
    void onPingProbeFailed(quint64 userId);
    // First consecutive miss on a peer we've measured before — treat as
    // transient: drop any retry text and let the seat fall back to the last
    // measurement instead of flashing unreachable.
    void onPingProbeSoftFailed(quint64 userId);
    // Put one seat's Link stat back to its ping or connection attempt, or show
    // a status in it (retrying, unreachable).
    void refreshSeatLink(quint64 userId);
    void setSeatLinkStatus(quint64 userId, const QString& text, LobbyTheme::Role role);
    void onPingMeasured(quint64 userId, int rttMs);
    void onPingMeasurementExpired(quint64 userId);
    // Everyone's predicted ping may have changed (LobbyClient::pingPredictionsChanged).
    void onPingPredictionsChanged();
    // A join's ping check (see onRoomJoinRequested) is over.
    void onPingCheckFinished(quint64 roomId, int pingMs, bool measured);

private:
    void buildUi();
    QWidget* buildLobbyView();
    QWidget* buildMarquee();
    QWidget* buildPlayBar();
    LobbyButton* makeDropButton(QWidget* parent);
    LobbyCard* buildBrowseView();
    void buildInRoomView();
    QWidget* buildChatColumn();
    QWidget* buildPlayersColumn();
    void     applyStylesheet();
    // After the lobby's colours change: restyles and repaints what holds them.
    void     refreshTheme();

    void     showUserMenu();
    void     updateUserChip();
    // Asks for a new name while staying connected. Only an accepted name
    // reconnects; if the lobby then refuses it, cancelling the prompt that
    // follows goes back to the old one instead of closing the lobby.
    void     changeUsername();
    // Disconnects and comes straight back, for what's only sent on connecting.
    void     rejoinLobby();
    // Why it can't now; empty when it can.
    QString  rejoinBlocked() const;
    void     connectAs(const QString& username, const QString& serverUrl);

    // Repopulate the browse-view ROM picker from m_roms (RMG-K library).
    void     populateBrowseRoms();

    // Resolve the game selected in the (editable) browse picker to its item data
    // {name, md5, file}. Falls back to matching the typed text to an item, so a
    // typed-but-not-committed entry still resolves. Shared by Quick Match and
    // Create Room. Empty map when nothing valid is selected.
    QVariantMap selectedBrowseRom() const;
    void refreshSameGameFilter();
    // The local cover art for a game in the library, or empty. Cached per MD5.
    QString coverPathForMd5(const QString& md5);

    // Show the disconnected lobby behind a compact modal username prompt.
    // No server connection is attempted until the prompt is accepted.
    void     promptForUsername(const QString& statusMessage = QString());
    QString  prefillUsername() const;
    bool     matchTransportInProgress() const;
    void     showMatchConnectionLostNotice();

    void refreshPlayerRow(QTreeWidgetItem* item, const LobbyClient::LobbyUser& u);
    void fillPlayerItem(QTreeWidgetItem* item, const LobbyClient::LobbyUser& u);
    void clearPlayerRows();
    QTreeWidgetItem* playerGroupForState(const QString& state) const;
    void placePlayerRow(QTreeWidgetItem* item, const LobbyClient::LobbyUser& u);
    void refreshPlayerGroups();
    // The players list keeps its state headings; sorting orders the players
    // under each one, and the filters hide rows like the name search does.
    enum class PlayerSort { Name, Ping, Region };
    bool playerRowBefore(const QTreeWidgetItem* a, const QTreeWidgetItem* b) const;
    void resortPlayers();
    void showPlayersFilterMenu();
    bool playersFiltered() const;
    // Right-click menu on rooms and matches; moderator-only "closeroom".
    void showAdminRoomMenu(quint64 roomId, const QPoint& globalPos);

    // ── Social (RollbackLobbySocial.cpp) ──
    // The menu on any player's name, everywhere a name appears.
    void showPlayerMenu(quint64 userId, const QPoint& globalPos);
    // The same, with the window it and its dialogs belong to.
    void showPlayerMenuOn(QWidget* owner, quint64 userId, const QPoint& globalPos, QWidget* opener = nullptr);
    void showPlayerMenuForName(const QString& name, const QPoint& globalPos);
    quint64 userIdForName(const QString& name) const;
    void connectChatView(ChatView* view);
    // Who a name in a chat log is now (ChatView::setUserResolver).
    quint64 chatUserNow(quint64 userId, const QString& name) const;
    void connectSocialSignals();
    void resetSocialState();
    bool socialEventFilter(QObject* watched, QEvent* event);
    void refreshChatTabIcons();
    // Anything that plays a sound or flashes the taskbar goes through this, so
    // Do not disturb and the per-sender limit apply to all of it.
    void alertFrom(quint64 userId);

    // Ignoring is per name and per PC; the server isn't involved. A player's
    // challenges and their messages (private ones and chat lines) are ignored
    // apart.
    bool ignoresChallenges(const QString& name) const;
    bool ignoresMessages(const QString& name) const;
    void setIgnored(const QString& name, bool challenges, bool messages);
    // Ignore challenges / Ignore messages, as check items in a player's menu.
    void addIgnoreItems(LobbyMenu& menu, const QString& name);
    void showIgnoredPlayers();
    // The card's Ignore: declines, and ignores the sender's challenges.

    // Challenges. From a room, startChallenge sends an invite to it; otherwise
    // it opens the challenge dialog with preferredMd5's game picked, if this PC
    // has it.
    void startChallenge(quint64 userId, const QString& preferredMd5 = QString());
    void onChallengeSent(const LobbyClient::Challenge& challenge);
    void onChallengeIncoming(const LobbyClient::Challenge& challenge);
    void onChallengeEnded(quint64 challengeId, quint64 toUserId, const QString& result);
    void onChallengeMissed(const LobbyClient::Challenge& challenge, const QString& reason);
    void answerChallenge(quint64 challengeId, bool accept);
    void cancelOutgoingChallenge();
    void expireChallengeLater(quint64 challengeId, qint64 expiresAtMs);
    void stopWatchingForRoom();
    void positionStageOverlays();
    // Why this PC can't challenge user now (or invite them, from a room), in
    // the few words a disabled item shows; empty when it can. The player menu
    // and the challenge log go by the same rules.
    QString challengeUnavailableReason(const LobbyClient::LobbyUser& user) const;
    // How long until someone who declined can be challenged again; 0: now.
    qint64 challengeCooldownSeconds(quint64 userId) const;
    // A card in the tray for a challenge that can't be sent, with
    // challengeUnavailableReason's why. The wait after a decline counts down on it.
    void showChallengeUnavailable(const LobbyClient::LobbyUser& user, const QString& why);
    QString challengeCooldownText(const QString& name, qint64 seconds) const;
    void tickCooldownOutcome();

    // The challenges tray (LobbyChallengeTray.hpp) and its log.
    void refreshChallengeTray();
    void scheduleChallengeTrayRefresh();
    void positionChallengeTray();
    // The top right corner of what drops from the top bar, in this window's
    // coordinates: the challenges tray and the Add local player popover.
    QPoint headerDropCorner() const;
    QList<ChallengeCardView> incomingChallengeViews();
    OutgoingChallengeView outgoingChallengeView();
    QList<ChallengeLogRowView> challengeLogRows() const;
    QString challengeOutcomeText(ChallengeLogOutcome outcome, LobbyTheme::Role* role) const;
    // Adds an entry to the log, unless it's about someone ignored.
    void logChallenge(ChallengeLogEntry entry, ChallengeLogOutcome outcome);
    void logIncomingChallenge(const LobbyClient::Challenge& challenge, ChallengeLogOutcome outcome);
    int unseenChallengeCount() const;
    void toggleChallengeLog();
    void openChallengeLog();
    void closeChallengeLog();
    void onChallengeLogClosed();
    void onChallengeLogAction(quint64 key);
    void onChallengeLogMessage(quint64 key);
    // This PC came out of a match: the tray says who challenged it meanwhile.
    void noteSelfPresence();
    void showMissedChallengesSummary();
    void dismissMissedChallengesSummary();

    // Private messages
    void openPrivateMessage(quint64 userId);
    void onPrivateMessage(const LobbyClient::ChatMessage& msg);
    void onPrivateMessageFailed(quint64 toUserId, const QString& reason);
    void refreshPrivateMessageStatus(quint64 userId);
    void sendCurrentPrivateMessage(const QString& text);
    // Whether this PC can write to them now: they take private messages, they
    // wrote to us lately (so we can answer), or we moderate.
    bool canMessage(const LobbyClient::LobbyUser& user) const;

    // Mentions
    // A message as chat HTML: escaped, with @names as links. mentionsMe says
    // whether it names someone on this PC.
    QString chatBodyHtml(const QString& message, bool* mentionsMe) const;
    QString chatMentionLineHtml(const QString& line) const;
    void    noteMention(const QString& channel, const LobbyClient::ChatMessage& msg);
    void    startMention(const QString& name);
    void    refreshMentionPopup();
    void    insertMention(const QString& name);
    void    refreshMentionJump();
    void    positionChatOverlays();
    // An icon inside a chat line; registers it with every chat view's document.
    QString chatIconHtml(const QString& icon, const QColor& color, int px) const;

    // Moderation
    void openSanctionDialog(bool ban, const QString& name, QWidget* owner);
    void showModerationDialog();
    void onModResult(const QString& action, const QString& target, const QString& ip, qint64 untilMs);
    // Ticks the running durations once a second.
    void updateMatchDurations();

    QString stateGlyph(const QString& state) const;
    void    appendChatLine(const QString& channel, const QString& text);
    void    appendChatSystemLine(const QString& channel, const QString& text,
                                 const QString& icon = QString(),
                                 LobbyTheme::Role role = LobbyTheme::Role::Muted);
    QString chatSystemLineHtml(const QString& text, const QString& icon, LobbyTheme::Role role) const;
    // One line of chat. bodyHtml is from chatBodyHtml. mine marks this PC's own
    // lines in a private conversation.
    QString chatMessageHtml(const QString& time, quint64 userId, const QString& who, const QString& bodyHtml,
                            bool fromAdmin, bool mine = false, bool fromPlayer = false) const;
    void    refreshChatInput();
    QWidget* makeCompose(QWidget* parent, QLineEdit** input);
    void refreshCompose(QLineEdit* input, StatusTag* as, int tab, bool connected);
    QString chatTitle(int tab) const;
    void syncChatPanels(const QMap<int, QList<int>>& groups, int returnedTab);
    void createChatPanel(const QList<int>& group, int selected);
    void selectPanelTab(int tab);
    void returnChatTab(int tab);
    void splitChat(int tab, bool beside);
    int visibleChatTabs() const;
    QWidget* chatCardFor(int tab) const;
    // A channel's message box (Lobby, Room or Spectators): what it says, and
    // whether it takes a message.
    void    refreshChannelCompose(QLineEdit* input, int tab, bool connected);
    void    setChatUnread(int tab, int count);
    void    setRoomChatVisible(bool visible);

    // Separated tabs live in the same splitter tree as the other lobby panels.
    void    setChatTabAvailable(int tab, bool available);
    // The fixed tabs, in the order they were last dragged into.
    void    restoreChatTabOrder();
    void    refreshChatSplit();
    void    refreshChatSplitButtons();
    // The tab the focused message box sends to, and whether a tab's lines are
    // on screen (selected, or in its own panel).
    int     activeChatTab() const;
    bool    chatTabShown(int tab) const;
    ChatView* chatViewFor(int tab) const;

    // Parse and execute a chat slash command (/login, /kick, /mute, /timeout,
    // /ban, /unban, /unmute, /modlist, /modhelp). Returns true if text was a
    // recognized command and was handled (so it must NOT be sent as chat).
    bool     handleSlashCommand(const QString& channel, const QString& text);

    // Flash the taskbar entry + play the system notification sound — called when
    // a new player takes a seat while we're in the room. No-ops the flash if the
    // lobby is already the active window (Qt handles that).
    void    notifyPlayerJoined();
    // Browse the lobby while keeping your seat, or return to the room. With
    // the room in a panel of its own, it's never away: returning shows where.
    void    switchToRoomsView();
    void    switchToInRoomView();
    bool    roomWindowOpen() const;
    // The room in a window of its own (RoomPopout), or back on the main page.
    // Remembered for the next room and the next session.
    void    setRoomPoppedOut(bool out);
    // What the room's dialogs open over: its own window while popped out, else the lobby.
    QWidget* roomDialogParent();
    // Selects the stage page and updates the room pop-out and overlays.
    void    layoutStage();
    void    refreshRoomTitleTip();
    // The room roster and metadata are server-owned and become invalid as soon
    // as the WebSocket drops. Clear them without touching an active match's
    // ICE ownership or lifecycle bookkeeping.
    void    clearServerRoomSnapshot();
    void    enterRoom(quint64 roomId, const QString& greetingChatLine);
    void    updateServerMeta();
    // The play bar's state: choosing a game, searching, watching, or in a room.
    void    refreshPlayBar();
    // Quick Match and Create Room take a connection and no room; they wait
    // while a challenge is out, and Create Room while searching.
    void    refreshPlayBarButtons();
    void    onPlayBarActionClicked();

    // Delay is local to this player. Auto resolves from this client's direct
    // RTTs. Prediction is room-wide and may be changed only by the host.
    // Both stay editable while this client plays the match; the running
    // session follows the live values handed to rmgk_gekko.
    int     worstLocalPeerPingMs() const;
    // The suggestion shown under your input delay.
    void    refreshDelaySuggestions();
    void    applyLocalFrameDelay(bool force);
    void    applyRoomPrediction(bool force);
    bool    inLiveMatch() const;
    void    updateRollbackSettingControls();
    void    refreshSettingHints();
    void    endLiveRollbackSettings();

    // Broadcaster lifecycle. startBroadcast arms the n02 recording sink + drain
    // timer and sends BROADCAST_BEGIN; stopBroadcast flushes and sends
    // BROADCAST_END. feedBroadcastBytes is the sink target (emulation thread).
    void startBroadcast(quint64 matchId);
    void stopBroadcast();
    void feedBroadcastBytes(const void* data, int len);

    // Begin spectating a broadcast match: tell the server and ask MainWindow to
    // launch a streaming-playback session with the ROM matching romMd5.
    void beginSpectate(quint64 matchId, const QString& gameName, const QString& romMd5);
    void launchSpectate(quint64 matchId, const QString& gameName, const QString& romPath);
    void startPendingSpectate();

    // ── Viewer windows and the Watching strip ──
    // A watch request for a match. A match already being watched, in the
    // main window or a window of its own, comes to the front instead.
    void requestWatch(quint64 roomId, bool newWindow);
    void openViewerWindow(const LobbyClient::LobbyRoomSummary& room);
    // A viewer window is gone; failure is why, shown once in the chat.
    void onViewerWindowClosed(quint64 matchId, const QString& failure);
    // Closes whichever window shows that match.
    void stopWatchingMatch(quint64 matchId);
    void focusStream(quint64 matchId);
    void refreshWatchTracker();
    // Who's playing a match, for a stream's name: "Alice vs Bob".
    QString streamTitle(quint64 matchId) const;
    // The words for a reason watching failed; the reason itself when it
    // isn't one this client knows (known says which).
    QString spectateReasonText(const QString& reason, bool* known = nullptr) const;
    bool watchingStream(quint64 matchId) const;
    // The match this PC plays in, or holds a seat in the room of: never watched.
    bool isOwnMatch(const LobbyClient::LobbyRoomSummary& room) const;
    void refreshRoomWatchButton();
    // The local ROM for a match's game, by MD5, else by name.
    QString romPathForMatch(const LobbyClient::LobbyRoomSummary& room) const;

    // Spectator chat keeps lines per stream, so the Spectators tab can show
    // the one picked in the Watching strip and switch without losing any.
    // The stream the tab shows (a watched match, or this player's own).
    quint64 chatStream() const;
    // Shows chatStream()'s lines if the tab shows another's (or anyway, to
    // reload them).
    void refreshSpectateChatView(bool reload = false);
    // Adds a line to a stream's chat, and to the tab when it's shown.
    void appendSpectateChatLine(quint64 matchId, const QString& html);
    void appendSpectateSystemLine(quint64 matchId, const QString& text, const QString& icon = QString());
    void sendSpectatorChatTo(quint64 matchId, const QString& message);
    // The tab shows while anything has a spectators' chat.
    void refreshSpectatorChatAvailability();

    // Shows the Spectators chat tab (and selects it) while watching a live
    // replay; hiding it returns the column to lobby chat.
    void setSpectatorChatVisible(bool visible);
    // Opens and closes the spectators' chat for this client as a player.
    void refreshPlayerSpectatorChat();
    // The lobby let its players read spectator chat, or stopped (LobbyClient::
    // spectatorChatSupportedChanged).
    void onSpectatorChatSharingChanged();
    // The Spectators tab shows this player's own match, whose chat the lobby
    // keeps from its players: only who's watching.
    bool ownSpectatorChatOff() const;
    void refreshSpectatorTab();
    // The strip over the Spectators tab: how many watch the stream it shows,
    // Show chat, and Over the game for a player's own match.
    void refreshSpectatorStrip();
    void showSpectatorCommentOverGame(const LobbyClient::ChatMessage& msg);

    // Seat API — 4 fixed slots rendered as port cards. Only cards 1..maxPlayers
    // are visible (others hidden via setVisible).
    struct SeatRow
    {
        PortCard* row      = nullptr;
        bool     isHost    = false;
        bool     isSelf    = false;
        bool     canKick   = false;
        QString  username;
        quint64  userId    = 0;           // seated user, 0 when empty
        quint64  peerId    = 0;           // the connection they play through, 0 when empty
        int      slot      = 0;           // 1-4, drives the per-player accent color
        int      frameDelay = -1;          // published local input delay
        int      iceAttempt = 1;            // current ICE generation, one-based
        int      iceMaxAttempts = 20;
        bool     inMatch   = false;          // plays in the room's running match
    };
    // The save data row's buttons: only their icons while the room is narrow.
    void fitSaveDataButtons();
    void setRoomDelayValue(int frames);
    void buildSeatRow(SeatRow& row, int slotIdx, QWidget* parent);
    void renderSeatEmpty(SeatRow& row);
    // Your delay's controls onto your own seat, and the mark on the other
    // seats on this PC that share it. After the seats change.
    void placeDelayControl();
    void renderSeatFilled(SeatRow& row, const QString& username, bool isHost,
                          bool isSelf, int pingMs, int frameDelay, bool canKick,
                          const QString& connectionType);

    // Seat reorder (host): dragging a seat's handle lifts a picture of its
    // card that follows the pointer from where it was grabbed. Letting go
    // over another seat asks the server to swap the two; Escape cancels.
    // While a match runs (ROOM_STATE "reseat") the players in it can be
    // dragged too, within the ports the match emulates: the swap stops
    // everyone at a cut like a late join and moves them to the new ports.
    // It's drawn inside the room window rather than as a system drag, whose
    // image rides the cursor and lands wherever the platform puts it.
    // Seats may be left sparse on purpose (P1 + P3 with P2 empty) — the core
    // sizes the session by the highest occupied seat, so a swap into an empty
    // seat is a supported move, not something to guard against.
    void beginSeatDrag(int slot, PortCard* card, const QPoint& globalPos);
    void moveSeatDrag(const QPoint& globalPos);
    // drop: swap with the seat under globalPos; otherwise just put it back.
    void endSeatDrag(const QPoint& globalPos, bool drop);
    int  seatSlotAtPos(const QPoint& pos) const;

    // Returns the local ROM path whose MD5 matches `md5` (case-insensitive), or
    // empty if the user doesn't have that ROM. Gates joining a room and resolves
    // the ROM at match start so both use identical matching.
    QString localRomPathForMd5(const QString& md5) const;

    // Cleanly abort a match that failed before emulation started (ROM missing or
    // pre-match sync failed/timed out): reset await state, tell the server the
    // match is over so the room returns to "waiting", reopen the ping anchor,
    // and surface `reason` in room chat. Prevents the dialog from getting stuck
    // on "Connecting…" with a half-started match.
    void abortMatchStart(const QString& reason);

    // Enable the host's Start button only once the room is startable: waiting,
    // 2+ players seated, AND a ping measured for every seated peer. Re-run from
    // both onRoomStateChanged (seats change) and onPingMeasured (ping lands),
    // since pings arrive asynchronously after seats populate.
    void refreshStartButton();
    // The match's status: in the app header's ticket, and over the seats of
    // a popped-out room.
    struct MatchStatus
    {
        QString title;
        QString sub;
        QString clock; // empty: no game on this PC to time
        bool playing = false;
    };
    MatchStatus matchStatus() const;
    // Shows the match's status where it goes while the room is in game, and only
    // then. Runs from refreshStartButton, when the room's page changes or pops
    // out, and every second for the clock.
    void refreshMatchBanner();

    // The lobby closing matches nobody plays and rooms nobody uses
    // (LobbyClient::idleCloseSupported; RollbackLobbyIdle.cpp). While this
    // PC plays a match, it says when its controllers were played; the
    // lobby's warnings show over the game, in the room and over the open
    // rooms, and what it closed stays over the open rooms until dismissed.
    struct IdleNotice
    {
        LobbyCard*   card      = nullptr;
        IconBadge*   badge     = nullptr;
        QLabel*      title     = nullptr;
        QLabel*      text      = nullptr;
        LobbyButton* stillHere = nullptr; // a waiting room's "I'm still here"
        IconButton*  dismiss   = nullptr; // what was closed, gone when read
    };
    // What the lobby closed for sitting idle: a match nobody played, a match
    // that reached its time limit, a match it's one of the two for (this PC
    // never got the warning that says which), or a waiting room.
    enum class IdleClosed { None, Match, MatchTime, MatchUnknown, Room };
    IdleNotice makeIdleNotice(QWidget* parent);
    // This PC plays match matchId from now on: reports start with one.
    void startIdleReports(quint64 matchId);
    void stopIdleReports();
    void onIdleTick();
    // inputChanges: rmgk_gekko::local_input_changes() now.
    void idleTick(std::uint64_t inputChanges);
    void onIdleWarning(const QString& scope, const QString& rule, quint64 roomId, quint64 matchId, int secondsLeft);
    void onIdleWarningCleared(const QString& scope, quint64 roomId, quint64 matchId);
    void clearIdleWarning();
    // The lobby closed the room (ROOM_LEFT "idle"): what it said it would
    // close, else what was going on in the room. Call before the room's state
    // is reset.
    IdleClosed idleClosedKind() const;
    void showIdleClosed(IdleClosed kind);
    void refreshIdleNotices();
    // The stage height at which the room just fits without scrolling, or 0
    // while it's popped out. With no room joined, for one with four seats.
    int roomFitHeight();
    void updateRecordingControls();
    // The line under the room's name: its game settings, then the session's
    // switches that are on. Hidden when there's nothing to name.
    void refreshRoomSummary();

    // Join limits (host-only room option): the highest ping to the host a
    // joiner may have, and whether a PC on Wi-Fi may join. Hidden on servers
    // without it; each limit also while the lobby doesn't allow it
    // (LobbyClient::joinLimitsAllowedChanged).
    void updateJoinLimitControls();
    void updateRoomSizeControls();
    // Room name (host-only, in any state, like the join limits): shown on
    // servers whose ROOM_STATE says "renamable". commitRoomName sends an edit
    // when it's finished, not per keystroke.
    void updateRoomNameControls();
    void commitRoomName();

    // Save data (host-only room option): the match starts from a save the
    // host picked, the game saves to memory, and any player can keep a copy.
    void updateSaveDataControls();
    // Host: pick the save the next match starts from; false when cancelled.
    bool pickStartingSave();
    // Host: tell the room which save that is.
    void publishHostSaveChoice();
    // The match's save is the starting save until the game changes it.
    void beginMatchSave();
    void onSaveDataTick();
    // Match over: take the last agreed save and offer to keep it.
    void finishMatchSave();
    // Host, between matches: Keep updated is on for a file that holds where
    // the last match left off, so the next match starts from that file, as
    // if it had been picked with "Keep this save file updated".
    void followKeptFile();
    // Host: Keep updated changed for the picked file, so the pick and the next
    // room made for the game say the same.
    void rememberKeepUpdated();
    void saveMatchSaveAs();
    bool writeMatchSave(const QString& file, QString* error = nullptr);

    // Game options (host-only room option): ROM patches from the packs in
    // Data/GameOptions, picked as a preset from the Session column's Game
    // Settings list or one by one in its Custom view. Hidden on servers
    // without them, in quick match, and for games without a pack.
    void updateGameOptionControls();
    bool onGameSettingsPicked(int index);
    void openGameSettings();
    // Host: makes these options the room's, with the preset they make up (a
    // pack's, else one of the host's saved sets, savedHint first), after
    // checking them against the ROM. False, with why, when they can't be.
    // remember: the host picked them, so the game's next room starts with
    // them, or they're its last unsaved set when they're custom.
    // lists: the stage lists of the options that take one, which go with
    // them as each option's param, named when a list is one of the pack's
    // preset lists or one the host saved.
    bool publishGameOptions(const QStringList& ids, const QMap<QString, QString>& lists, QString* error,
                            const QString& savedHint = QString(), bool remember = true);
    // The room's preset is a set its host saved, not one of the packs'.
    bool roomPresetIsHostsSavedSet() const;
    // Whether this PC's ROM for the game takes these options, by the packs' rules too.
    bool checkGameOptionsOnRom(const QString& romMd5, const QStringList& ids, const QMap<QString, QString>& lists,
                               QString* error) const;
    // The room's stage lists (its options' params), option id -> code.
    QMap<QString, QString> roomGameOptionLists() const;
    // Why the room can't take a stage list (a lobby server from before
    // params), or empty.
    QString stageListsUnavailable() const;
    // Host: a saved set was made, renamed or deleted; a room using one hears
    // its new name, or that it's custom now.
    void onSavedGameSettingsChanged();
    // The lobby's rulesets changed (LobbyClient::gameRulesetsChanged): the
    // Game settings lists, Create Room's and a Game Settings view that's open
    // offer the new set and name rooms by it. No room's settings change: a
    // room on one that's gone keeps its options, and its host's list shows
    // them as custom.
    void onGameRulesetsChanged();
    // Host: the server didn't take the saved set's name it was sent (its
    // moderation filter), so the options go again as custom.
    void onGameOptionsResyncTimeout();
    // How many options the room can have on: this client's limit, or an older
    // server's.
    int gameOptionsLimit() const;
    // Players in the room's seats, those on the same PC as another included.
    int seatedPlayers() const;
    // What a match with this many players is played with: the room's options,
    // and what its preset adds for that many (Teams at 4). By id, in pack order.
    QStringList matchGameOptionIds(int players) const;
    // The options a match with the players seated now would be played with
    // that need a blank save, by this client's packs; empty when none do.
    QStringList blankSaveGameOptions() const;
    // Host: what the next match starts from, as the room is told: the pick,
    // or a blank save while blankSaveGameOptions() has any (the pick is kept
    // for when it doesn't). label: what the room shows for it.
    CoreNetplaySaveData hostStartingSave(QString* label = nullptr) const;
    // Host: tells the room again when what it shows isn't what the next match
    // starts from, by its bytes or its name: game settings or seats changed
    // whether it needs a blank save, or a match moved the pick on.
    void syncHostSaveChoice();
    // An option's name in this client's language when its own pack for the
    // game knows the id, else the host's label. Tips add the pack's description.
    QStringList gameOptionLabels(const QString& romMd5, const QList<LobbyClient::LobbyGameOption>& options) const;
    BrowseGameSettings browseGameSettings(const LobbyClient::LobbyRoomSummary& room,
                                          const GameSettingsCatalog& catalog) const;
    QString gameOptionsTip(const QString& romMd5, const QList<LobbyClient::LobbyGameOption>& options,
                           const LobbyClient::LobbyGameOption& preset) const;
    // The preset a set of options makes up, in this client's language when its
    // packs have it: the room's word for it, else this client's packs' match
    // for the set (a server from before presets). Empty for custom options.
    QString gameOptionsPresetName(const QString& romMd5, const QList<LobbyClient::LobbyGameOption>& options,
                                  const LobbyClient::LobbyGameOption& preset) const;
    // Marks a room whose host uses custom codes or patches in the lists.
    static void markModded(const LobbyClient::LobbyRoomSummary& room, BrowseGameSettings& settings);
    // What a room's or match's game settings are called, for a tag or the
    // Game settings list: the preset, the one option, or "Custom (n)". Its
    // stage list is in gameOptionsTip(). Hidden options aren't counted or
    // named (unless only hidden ones are on). Empty with none on.
    QString gameOptionsTag(const QString& romMd5, const QList<LobbyClient::LobbyGameOption>& options,
                           const LobbyClient::LobbyGameOption& preset) const;
    // The preset's name, or the options' names: what a sentence about the
    // room's game settings names.
    QString gameOptionsNames(const QString& romMd5, const QList<LobbyClient::LobbyGameOption>& options,
                             const LobbyClient::LobbyGameOption& preset) const;

    // A room made through Create Room: its host's choices in it are remembered
    // for its game (CreateRoomDialog::romSettingsGroup), and the next room made
    // for the game starts with them (custom game settings aside).
    void rememberRoomChoices(const QVariantMap& choices);
    void restoreRoomChoices();

    LobbyClient* m_client = nullptr;

    bool    m_connectPromptOpen = false;
    QString m_connectPromptMessage;
    bool    m_matchConnectionLostNoticeShown = false;

    // ── Top bar ──
    LobbyBand* m_marquee   = nullptr;
    QLabel*  m_brandLabel  = nullptr;
    QHBoxLayout* m_headerArea = nullptr;
    QPushButton* m_userChip = nullptr;
    UserAvatar*  m_userAvatar = nullptr;
    QLabel*      m_userName = nullptr;
    CountryFlag* m_userFlag = nullptr;
    IconLabel*   m_userRoleIcon = nullptr;
    QLabel*      m_userRole = nullptr;

    // ── Main panels ──
    PanelLayout* m_panelLayout   = nullptr;  // where the stage, players and chat sit
    QSplitter*   m_browseSplitter = nullptr; // Live gallery / open rooms divider
    QTreeWidget* m_playersTree   = nullptr;
    QLabel*      m_playersCount  = nullptr;
    QLineEdit*   m_playersSearch = nullptr;
    IconButton*  m_playersFilterButton = nullptr;
    // Kept between sessions. An empty region shows every region; 0 every ping.
    PlayerSort   m_playerSort = PlayerSort::Name;
    QString      m_playerRegionFilter;
    bool         m_playerHideWifi = false;
    int          m_playerMaxPing = 0;
    // This client's own row, fixed above the scrolling list, then the other
    // players on this PC. Each plays on their own controller; see
    // LobbyClient::LocalPlayer.
    QFrame* m_selfRowBox = nullptr;
    QTreeWidget* m_selfRow = nullptr;
    void buildLocalRoster();
    void refreshLocalRoster();
    void refreshRosterAdd();
    void openRosterEditor();
    void showRosterEditor();
    void closeRosterEditor();
    // Input settings, on the controller picked in the editor.
    void openRosterControllerSettings();
    void submitRosterEditor();
    void placeRosterPopover(bool opening = false);
    void onLocalPlayerFailed(const QString& name, const QString& reason);
    void onQuickMatchRefused(const QString& reason);
    void fillControllerCombo(QComboBox* combo, int current, quint64 exceptUserId) const;
    int nextFreeController() const;
    // The editor's list again, on that controller, or the next free one (-1).
    void refreshRosterController(int current);
    QSet<int> localControllersInUse(quint64 exceptUserId) const;
    // Under the editor's controller: what it reads, or why it can't play.
    void showRosterControllerNote();
    QString nextRememberedLocalName() const;
    void warnAboutLocalControllers();
    QWidget*     m_rosterBox      = nullptr;
    QVBoxLayout* m_rosterRows     = nullptr;
    QWidget*     m_rosterEditor   = nullptr;
    QLineEdit*   m_rosterName     = nullptr;
    QComboBox*   m_rosterController = nullptr;
    QToolButton* m_rosterControllerSettings = nullptr;
    QLabel*      m_rosterControllerNote = nullptr;
    QLabel*      m_rosterError    = nullptr;
    QPushButton* m_rosterAdd      = nullptr;
    QString      m_rosterSubmittedName; // sent to the server, not answered yet
    int          m_rosterSeatsShown = 1; // the room list was last drawn for this many
    QList<QTreeWidgetItem*> m_playerGroups; // one heading per state
    // Peers we've already posted an "couldn't reach" notice about, so the 3s
    // seat refresh doesn't repeat it every tick. Cleared on a measurement.
    QSet<quint64> m_probeFailureAnnounced;
    LiveGallery* m_liveGallery   = nullptr;
    RoomsColumn* m_roomsColumn   = nullptr;
    QTimer*      m_matchDurationTimer = nullptr;
    ChatView*    m_chatViewLobby = nullptr;
    ChatView*    m_chatViewRoom  = nullptr; // room chat, the Room tab
    ChatView*    m_chatViewSpectate = nullptr; // spectators' chat, watching or playing
    // Above that chat for a player: how many are watching, and the overlay switch.
    QWidget*     m_spectatorStrip = nullptr;
    IconLabel*   m_spectatorEye   = nullptr;
    QLabel*      m_spectatorCount = nullptr;
    ToggleSwitch* m_spectatorOverlayToggle = nullptr;
    // Show chat, on that strip for players and viewers: off, spectators'
    // lines are kept but not shown, here or over the game; the count stays.
    ToggleSwitch* m_spectatorChatToggle = nullptr;
    QLabel*      m_spectatorChatHiddenNote = nullptr; // in the chat's place while it's hidden
    bool         m_spectatorChatHidden = false;
    QBoxLayout*  m_spectatorToggles = nullptr; // the strip's switches: side by side, or stacked where it's narrow
    // Who's watching, under the strip, where the server names them
    // (viewerListSupported). The strip's count opens and closes it over the
    // chat; with the chat hidden it takes the chat's place.
    QPushButton* m_spectatorListToggle = nullptr; // the eye, the count, a chevron
    IconLabel*   m_spectatorListChevron = nullptr;
    QWidget*     m_spectatorListBox = nullptr;
    QTreeWidget* m_spectatorList = nullptr;       // rows as the players list draws them
    QLabel*      m_spectatorListEmpty = nullptr;  // nobody watching yet
    QLabel*      m_spectatorListMore = nullptr;   // counted, but not in the lobby's list
    QFrame*      m_spectatorListRule = nullptr;   // between the list and the chat
    bool         m_spectatorListOpen = true;      // kept between sessions
    void refreshSpectatorList(const QList<quint64>& viewerIds, int viewerCount);
    ChatTabBar*  m_chatTabs      = nullptr; // Global | Room | Spectators | a tab per private conversation
    QStackedWidget* m_chatStack  = nullptr; // one view per tab, at its tab's id
    QLineEdit*   m_chatTopInput  = nullptr; // sends to the selected tab
    QLineEdit*   m_chatInput     = nullptr; // the message box in use, in any chat panel
    QWidget*     m_chatCard      = nullptr;
    StatusTag*   m_composeAs     = nullptr; // who on this PC a private reply is from
    // Room only shows while seated, Spectators only while watching. Private
    // conversations' tabs come after these (m_privateChats). These are tabs' ids
    // (ChatTabBar::tabId), as is any "tab" here: a tab's index is only its place
    // in the bar, where tabs can be dragged around.
    enum ChatTab { kChatTabLobby, kChatTabRoom, kChatTabSpectators, kChatTabCount };
    int          m_chatUnread[kChatTabCount] = {};
    bool         m_chatMentioned[kChatTabCount] = {}; // an unseen line in that tab names this PC
    // Lines naming this PC below where the reader has scrolled, as block numbers.
    QList<int>   m_pendingMentions[kChatTabCount];
    MentionPopup* m_mentionPopup = nullptr;
    QPushButton* m_mentionJump   = nullptr;
    int          m_mentionJumpTab = -1; // the tab the jump button scrolls
    // Split chat.
    bool         m_chatTabAvailable[kChatTabCount] = { true, false, false }; // the channel exists now
    bool         m_pendingChatSplit = false; // split when another tab becomes available
    bool         m_pendingChatBeside = false;
    QWidget*     m_chatTopCompose = nullptr;
    struct ChatPanel
    {
        LobbyCard* card = nullptr;
        ChatTabBar* tabs = nullptr;
        QWidget* page = nullptr;
        QWidget* body = nullptr;
        QLineEdit* input = nullptr;
        StatusTag* as = nullptr;
    };
    QHash<int, ChatPanel> m_chatPanels;
    bool m_groupingIncomingChat = false;
    QHash<int, QString> m_chatDrafts;
    int m_topDraftTab = -1;
    IconButton*  m_chatSplitButton = nullptr;
    IconButton*  m_cancelChatSplit = nullptr;
    PrivateChats* m_privateChats = nullptr;
    quint64      m_lastPmLocal   = 0; // who /r answers: this PC's side...
    quint64      m_lastPmRemote  = 0; // ...and theirs
    // When each player last wrote to this PC. The lobby lets us answer for a
    // while even if their PC has private messages off.
    QHash<quint64, qint64> m_pmReceivedMs;

    QStringList  m_ignoredChallenges;
    QStringList  m_ignoredMessages;
    bool         m_doNotDisturb = false;
    QHash<quint64, qint64> m_lastAlertMs; // per sender

    // ── Challenges ──
    ChallengesButton* m_challengesButton = nullptr;
    ChallengeTray* m_challengeTray = nullptr;
    bool         m_challengeTrayRefreshQueued = false;
    QList<LobbyClient::Challenge> m_incomingChallenges; // oldest first, as the tray shows them
    LobbyClient::Challenge m_outgoingChallenge;         // id 0 when there's none
    QPointer<QDialog> m_challengeDialog;
    QPointer<QDialog> m_sanctionDialog;
    // Who the last challenge went to, and its game, for a refusal that names neither.
    QTimer* m_cooldownTimer = nullptr;
    QHash<quint64, qint64> m_challengeCooldownUntil;
    // The tray's card counting one of those down (ChallengeTray::showOutcome), and who it's about.
    int          m_cooldownOutcome = 0;
    quint64      m_cooldownOutcomeUserId = 0;
    QString      m_cooldownOutcomeName;
    QString      m_challengeTargetName;
    QString      m_challengeTargetGame;
    QString      m_challengeTargetMd5;
    // What this PC last said yes to, for the line in the room chat once it's in.
    LobbyClient::Challenge m_acceptedChallenge;
    // Log entries nobody had seen when the log opened; they stay marked until it closes.
    QSet<quint64> m_freshLogKeys;
    // Whether the lobby has this PC in a match, since when, and since when the
    // summary of what it missed counts.
    bool         m_selfPlaying = false;
    qint64       m_playingSinceMs = 0;
    qint64       m_missedSummarySinceMs = 0;

    // ── Moderation ──
    UndoToast*   m_toast = nullptr;
    ModerationDialog* m_moderationDialog = nullptr;
    QString      m_moderatorName;
    QString      m_undoAction;
    QString      m_undoIp;
    // LobbyTheme::styleKey of the sheet applied: light or dark, and the color scheme.
    int          m_appliedStyleKey = -1;

    // ── The stage: the browser and room pages ──
    QWidget*     m_stage      = nullptr;
    LobbyCard*   m_browsePage = nullptr;
    RoomActionBar* m_roomActions = nullptr;
    QWidget*     m_roomCommands = nullptr;
    void applyRoomPanelStyle();
    void fitRoomActions();
    // The room's chat, in the room beside its seats (PanelLayout decides
    // where): its card, put there or taken out by PanelLayout's rebuild.
    QPointer<QWidget> m_roomChatHosted;
    void hostRoomChat(QWidget* card, int side);
    bool roomChatInRoom() const;
    // Where the room's chat can go, from its header or its tab.
    void addRoomChatPlaces(LobbyMenu& menu);
    void moveRoomChat(const QString& place);
    QString roomChatPlace() const;
    RoomWindow*  m_roomWindow = nullptr;
    bool         m_roomPageRequested = true;
    RoomPopout*  m_roomPopout = nullptr; // the room's own window, once it has popped out
    // The room over the room lists, or in a panel of its own beside them
    // (PanelLayout decides where, and calls placeRoom on each rebuild). The
    // panel shows only while there's a room in it, in the lobby window.
    QWidget*     m_roomPanelHost = nullptr;
    bool         m_roomApart = false;
    void placeRoom(bool apart);
    // over or panel: from the room's title bar (its button and its menu).
    void addRoomPlaces(LobbyMenu& menu);
    void moveRoom(const QString& place);
    QString roomPlace() const;

    // ── Cards or Docked (setDockedLayout): what changes between them ──
    bool         m_docked = false;
    LobbyCard*   m_playersCard = nullptr;
    void applyDockedLayout();
    QString      m_renameUsername;          // reconnect under this once disconnected
    bool         m_rejoining = false;       // reconnect under the same name once disconnected
    QString      m_renameFallbackUsername;  // ...and back to this if it's refused

    // ── The launcher in the app header: a game to play, or the ticket for a
    //    search, a stream being watched or the room this PC is in ──
    QWidget*        m_playBar      = nullptr;
    QStackedWidget* m_playBarStack = nullptr; // game picker / ticket
    QWidget*        m_ticketPage   = nullptr;
    QString         m_ticketTitleText;
    void fitBrowseActions();
    bool            m_ticketValueWanted[2] = {};
    void refreshTicketFit();
    CartridgeTile*  m_pickerTile   = nullptr;
    ElidedLabel*    m_pickerName   = nullptr;
    // The badge and words, as wide as they are; then a rule, then the numbers.
    QWidget*        m_ticketIdentity = nullptr;
    QWidget*        m_ticketDivider  = nullptr;
    IconBadge*      m_ticketBadge  = nullptr;
    LedDot*         m_ticketLed    = nullptr;
    Spinner*        m_ticketSpinner = nullptr;
    QLabel*         m_ticketTitle  = nullptr;
    ElidedLabel*    m_ticketSub    = nullptr;
    QWidget*        m_ticketValueBoxes[2] = {};
    QLabel*         m_ticketValues[2] = {};
    QLabel*         m_ticketCaptions[2] = {};
    LobbyButton*    m_ticketAction = nullptr;
    LobbyButton*    m_browseRoomsBtn = nullptr;
    LobbyButton*    m_ticketLeave  = nullptr;
    LobbyButton*    m_ticketDrop   = nullptr;

    // The room window's title bar
    GameBadge*   m_roomBadge     = nullptr;   // the room's game
    ElidedLabel* m_roomTitle     = nullptr;   // room and game names, with room details in the tooltip
    RoomSummary* m_roomSummary   = nullptr;   // the rules that are on, under the name
    IconButton*  m_roomSettingsButton = nullptr;
    // Game settings, the session's switches, prediction, seats and join limits.
    DropPanel*   m_roomSettingsPanel  = nullptr;

    // Delay is locally editable for every player, on their own port;
    // prediction is room-wide and host-editable. Both stay editable during
    // this client's own match.
    DelayControl* m_delayControl      = nullptr;
    FrameStepper* m_delayStepper      = nullptr;   // m_delayControl's
    ChipToggle*   m_delayAutoCheck    = nullptr;   // m_delayControl's
    FrameStepper* m_predictionStepper = nullptr;
    QLabel*       m_roomSettingsHint  = nullptr;
    IconLabel*    m_roomSettingsLock  = nullptr;
    // In the room settings, while a match is on: why the switches are greyed out.
    QLabel*       m_sessionLockNote   = nullptr;
    bool       m_suppressSettingsSignal = false;  // guard against ROOM_STATE → setChecked echo

    // Per-player local toggle: when checked, this client writes a .krec of the
    // match (the player who checks it records, same as the p2p/kaillera lobbies).
    // Drives the shared n02_kaillera_recording_enabled flag; not synced to the room.
    // A late joiner's replay starts from the frame they join.
    QCheckBox* m_recordCheck  = nullptr;
    // The same for .rmgr match recordings; shown only while that feature is on.
    QCheckBox* m_rmgrRecordCheck = nullptr;

    // Host-only room option: the next match can take players mid-game.
    // Hidden on servers without the option.
    QCheckBox* m_lateJoinCheck = nullptr;

    QWidget*      m_joinLimitsBox   = nullptr;
    // The label's row, with the ping list; Wired only is on the row under
    // it, or in the list's place while the lobby allows no ping limit.
    QHBoxLayout*  m_joinLimitsRow   = nullptr;
    QWidget*      m_wiredOnlyRow    = nullptr;
    QComboBox*    m_joinPingCombo   = nullptr;
    QCheckBox*    m_wiredOnlyCheck  = nullptr;
    bool          m_roomHasJoinLimits = false;
    int           m_roomMaxPing = 0;
    bool          m_roomWiredOnly = false;

    // The room's name, editable by the host. Hidden on servers that can't
    // rename rooms. Shown while it's sent, a new name gives way to the
    // room's at the server's next room state (a refusal sends one at once),
    // or after a few seconds without one.
    QWidget*      m_roomNameBox     = nullptr;
    QLineEdit*    m_roomNameEdit    = nullptr;
    QTimer*       m_roomNameResync  = nullptr;
    QString       m_sentRoomName;
    bool          m_roomRenamable   = false;

    // Host-only, while the room waits: how many seats it has. Hidden on
    // servers that can't change it, and in quick match and challenge rooms.
    QWidget*      m_roomSizeBox     = nullptr;
    QButtonGroup* m_roomSizeGroup   = nullptr;
    QLabel*       m_roomSizeHint    = nullptr;
    bool          m_roomResizable   = false;
    int           m_roomMaxPlayers  = 0;
    int           m_roomSeatedCount = 0;

    // Host-only room option: the next match starts from the host's pick of
    // save data instead of a blank save. Hidden on servers without it.
    QCheckBox*    m_saveDataCheck     = nullptr;
    // Under it: why it's off while the game settings need a blank save.
    QLabel*       m_saveDataLockNote  = nullptr;
    // At the room's foot, over the action bar.
    QWidget*      m_saveDataRow       = nullptr;
    QLabel*       m_saveDataNote      = nullptr;   // which save, and how the match's stands
    LobbyButton*  m_saveDataChangeBtn = nullptr;   // host, waiting room
    LobbyButton*  m_saveDataSaveAsBtn = nullptr;   // everyone, from match start
    ToggleSwitch* m_saveDataKeepCheck = nullptr;   // keep the Save As file updated

    // Host-only room option: game settings, first in the room settings. The
    // list holds Default, the packs' presets, the host's saved sets and, while
    // the room has one, its custom set; the button opens the options one by
    // one (Customize for the host, View for everyone else).
    QWidget*             m_gameSettingsRow = nullptr;
    GameSettingsCombo* m_gameSettingsCombo = nullptr;
    LobbyButton*         m_gameSettingsButton = nullptr;
    // Open while the host edits, or anyone looks: a view follows the room.
    QPointer<GameSettingsDialog> m_gameSettingsDialog;
    // Puts the list back to what the room has when the server ignores a change.
    QTimer*              m_gameOptionsResync = nullptr;
    // The change last sent, while its ROOM_STATE hasn't come: a saved set's
    // or saved stage list's name that doesn't come back was refused. Refused
    // names go without a name for the rest of the session.
    // Host: this PC's custom GameShark codes for the room's game. They go
    // out with the room's options, so the other players are asked.
    void readHostCodes();
    QList<LobbyClient::LobbyGameOption> hostCodeEntries(qsizetype gameOptions) const;
    // Tells the room again when it shows other codes than the host's.
    void syncHostCodes();
    QList<CustomContent::Code> m_hostCodes;
    QString              m_hostCodesMd5;
    // The server didn't take their names, or not even numbers for names.
    bool                 m_hostCodeNamesRefused = false;
    bool                 m_hostCodesRefused = false;
    bool                 m_hostCodesNoPlaceTold = false;
    QStringList          m_sentCustomCodes;
    QList<LobbyClient::LobbyGameOption> m_sentGameOptions;
    LobbyClient::LobbyGameOption m_sentGameOptionsPreset;
    // The saved stage lists' names in it (label by option id).
    QMap<QString, QString> m_sentSavedListNames;
    QSet<QString>        m_refusedSavedNames;
    // Holds back a pick from the list until the host stops on one.
    QTimer*              m_gameSettingsPick = nullptr;

    // When checked, the room host streams replay bytes so others can spectate,
    // independently of whether a local .krec file is saved. On the emulation thread,
    // bytes are staged into m_broadcastBuf (under m_broadcastMutex) by the n02 sink
    // and drained to the WebSocket by m_broadcastDrainTimer on the UI thread.
    QCheckBox*    m_broadcastCheck    = nullptr;
    QTimer*    m_broadcastDrainTimer  = nullptr;
    QMutex     m_broadcastMutex;
    QByteArray m_broadcastBuf;
    bool       m_broadcasting   = false;
    quint64    m_broadcastMatchId = 0;
    // Wall-clock of the last savestate-keyframe request (0 = request one now). The
    // drain tick requests a keyframe at the lobby's interval and polls for the result.
    qint64     m_lastKeyframeRequestMs = 0;
    // Keyframes on demand, fixed at startBroadcast to match what BROADCAST_BEGIN
    // told the lobby: no timer, the lobby asks with BROADCAST_KEYFRAME_REQUEST.
    // m_keyframeWanted holds an ask until the drain tick finds no upload busy.
    bool       m_keyframeOnDemand = false;
    bool       m_keyframeWanted   = false;

    // Non-zero while this client is spectating a broadcast match (the match id
    // we asked the server to stream). Cleared when the spectate session ends.
    quint64    m_spectatingMatchId = 0;
    // The match whose spectators this client, as a player, last chatted with. It
    // stays set after that chat closes, so the lines stay readable until the next
    // match or leaving the room. Live means it can still be posted to.
    quint64    m_playerChatMatchId = 0;
    bool       m_playerChatLive = false;
    QStringList m_roomSubText; // room details for the title tooltip, before the viewer count
    // The match to watch next, once the live replay on screen has closed.
    struct PendingSpectate
    {
        quint64 matchId = 0;
        QString gameName;
        QString romPath;
    };
    PendingSpectate m_pendingSpectate;
    // Session boundary guard. The persistent lobby socket can still deliver krec
    // chunks from a PREVIOUS watch of the same match after we re-subscribe (same
    // matchId, so they'd otherwise pass the filter and corrupt the new replay).
    // The server always sends SPECTATE_BEGIN first on a fresh subscribe, after all
    // the stale data on the wire — so we drop every keyframe/data message until we
    // see the BEGIN for the current subscribe. Reset false in beginSpectate.
    bool       m_spectateStreamArmed = false;

    // Live replays in windows of their own, each its own process.
    StreamViewerHost* m_viewerHost = nullptr;
    WatchTracker*     m_watchTracker = nullptr;
    StreamViewer::State m_mainStreamState = StreamViewer::State::Connecting;
    bool       m_mainStreamMuted = false;
    // The stream picked in the Watching strip for the Spectators chat, and
    // the viewer window opened or picked last; see chatStream().
    quint64    m_chatStreamPick = 0;
    quint64    m_lastViewerStream = 0;
    quint64    m_chatStreamShown = 0; // whose lines m_chatViewSpectate holds
    QHash<quint64, QStringList> m_spectateChatLines;
    // Each watched stream's name, kept after its room leaves the list.
    QHash<quint64, QString> m_streamTitles;
    // Every icon put in a chat line, so a stream's lines can be shown again
    // after the view was cleared (clearing drops a document's images).
    mutable QHash<QString, QPixmap> m_chatIcons;

    // Seat rows (always 4 — slots beyond maxPlayers are hidden)
    SeatRow    m_seats[4];
    QWidget*   m_seatsBox        = nullptr; // holds the port cards
    bool       m_canReorderSeats = false;   // host && room waiting
    QPoint     m_seatDragStartPos;          // press point, to clear the drag threshold
    int        m_seatDragSlot    = 0;       // slot pressed, not dragged yet (0 = none)
    int        m_seatDraggingSlot = 0;      // slot being dragged (0 = none)
    int        m_seatDropSlot    = 0;       // seat under the pointer, ringed (0 = none)
    QLabel*    m_seatGhost       = nullptr; // the lifted card, over the room window
    QPoint     m_seatGhostGrab;             // the grab point on the ghost
    QObject*   m_seatDragTracker = nullptr; // app-wide filter while dragging

    // Drives PING_PROBE_REQUEST → UDP PROBE → PROBE_REPLY refresh cycle for
    // each peer seated in the current room. Started when a room is entered,
    // stopped when it's left. Inactive (and unused) outside rooms.
    QTimer*    m_pingProbeTimer = nullptr;

    // In-room action bar
    LobbyButton* m_startBtn      = nullptr;
    LobbyButton* m_roomWatchBtn  = nullptr;
    LobbyButton* m_dropBtn       = nullptr;
    LobbyButton* m_backToGameBtn = nullptr;
    LobbyButton* m_leaveBtn      = nullptr;
    Spinner*     m_whySpinner    = nullptr;
    IconBadge*   m_whyBadge      = nullptr;
    ElidedLabel* m_whyTitle      = nullptr;
    LobbyButton* m_lagStatsBtn   = nullptr;

    // The match status and clock above the seats.
    LobbyCard*   m_matchBanner   = nullptr;
    LedDot*      m_matchLed      = nullptr;
    ElidedLabel* m_matchTitle    = nullptr;
    ElidedLabel* m_matchClock    = nullptr;
    ElidedLabel* m_matchSub      = nullptr;
    // When this client's game started (notifyEmulationStarted). The clock
    // only shows while m_emulationActive, so an old value is never read.
    qint64       m_matchClockStartMs = 0;

    // Idle close (see makeIdleNotice). Times are steady-clock milliseconds.
    IdleNotice m_idleRoomNotice;   // over the seats
    IdleNotice m_idleBrowseNotice; // over the open rooms
    struct IdleWarning
    {
        QString scope;          // "match" or "room"; empty: none
        QString rule;           // "matchIdle", "roomIdle" or "matchMax"
        quint64 roomId = 0;
        quint64 matchId = 0;    // scope "match"
        qint64 deadlineMs = 0;  // when the lobby closes it
        qint64 answeredMs = 0;  // this PC's input went off after it (hidden); 0: not yet
        qint64 stillHereMs = 0; // "I'm still here" sent, waiting to hear back
        // Input puts it off: not a match's time limit.
        bool answerable() const { return rule != QLatin1String("matchMax"); }
    };
    IdleWarning m_idleWarning;
    QTimer* m_idleTimer = nullptr;
    quint64 m_idleMatchId = 0;             // the match this PC reports input for
    std::uint64_t m_idleInputReported = 0; // rmgk_gekko::local_input_changes() then
    qint64 m_idleReportedMs = 0;           // ...and when
    QString m_idleOverlayText;             // what the game's screen says
    IdleClosed m_idleClosed = IdleClosed::None;

    // Trades lag numbers with the other players during a match, for /lagstat
    // and the Lag Stats window.
    LagStatsExchange* m_lagStats = nullptr;
    class LagStatsDialog* m_lagStatsDialog = nullptr;
    quint64 m_lagStatsRoomId = 0; // the room the last match with lag stats was played in

    // Browse-view action buttons
    LobbyButton* m_quickMatchBtn = nullptr;   // primary CTA
    LobbyButton* m_createRoomBtn = nullptr;
    QComboBox*   m_browseRomCombo = nullptr;   // library game picker (feeds Create Room)
    qint64       m_searchStartedMs = 0;
    int          m_searchQueueSize = 0;
    QString      m_searchingGame;

    QHash<quint64, QTreeWidgetItem*> m_userItems;

    class CreateRoomDialog* m_createRoomDialog = nullptr;
    // The game of the room this client made through Create Room, while in it,
    // and whether that room got its remembered choices yet. The custom game
    // settings picked for it, which aren't remembered as a choice.
    QString m_createdRoomMd5;
    bool    m_createdRoomRestored = false;
    QStringList m_createdRoomOptions;
    QMap<QString, QString> m_createdRoomLists;

    QString  m_username;
    const QAction* m_settingsAction = nullptr;
    const QAction* m_inputSettingsAction = nullptr;
    QString  m_lastRoomName;
    QString  m_serverUrl;
    quint64  m_currentRoomId = 0;
    bool aloneInRoom() const;
    struct RoomSwitch
    {
        quint64 roomId = 0;
        QString password;
    };
    RoomSwitch m_roomSwitch;
    // Gives up a switch whose ROOM_LEAVE gets no answer, or whose game doesn't
    // close: every other join waits for it.
    QTimer* m_roomSwitchTimeout = nullptr;
    void finishRoomSwitch();
    void onRoomSwitchTimeout();
    void tryJoinRoom(quint64 roomId, const std::optional<QString>& password);

    // A join waiting on its ping check: the room takes players within a ping,
    // and there's no measurement to its host yet. roomId 0 when none.
    struct PendingPingCheck
    {
        quint64 roomId = 0;
        quint64 hostId = 0;
        QString password;
        QString roomName;
        QString hostName;
        int maxPing = 0;
    };
    PendingPingCheck m_pingCheck;
    void cancelPendingPingCheck();
    // Asking about a room's custom codes and patches: before a join, before
    // watching its match, and in the room when the host turns some on. One
    // question at a time; it follows the room while it's open.
    enum class ContentUse { InRoom, Join, Watch, WatchInWindow };
    struct ContentRequest
    {
        ContentUse use = ContentUse::InRoom;
        quint64 roomId = 0;
        // A join's, already typed (tryJoinRoom).
        std::optional<QString> password;
        QList<CustomContent::Item> items;
        QPointer<CustomContentDialog> dialog;
    };
    ContentRequest m_contentRequest;
    // The room's custom content as its list has it.
    QList<CustomContent::Item> listedContent(quint64 roomId) const;
    // The room's custom content, all of it, or none once it's all accepted.
    QList<CustomContent::Item> contentToAccept(quint64 roomId) const;
    // Asks if there's anything to ask about; true while the answer is open.
    // A yes goes on with the join or the watch.
    bool askAboutContent(ContentUse use, quint64 roomId, const std::optional<QString>& password = std::nullopt);
    void showContentRequest(QList<CustomContent::Item> items);
    void refreshContentRequest();
    void closeContentRequest();
    void onContentAnswered(bool accepted);
    void continueAfterContent(ContentUse use, quint64 roomId, const std::optional<QString>& password);
    // In a room, not playing: asks about what this player hasn't accepted.
    void askAboutRoomContent();
    // A match was refused, and may have custom content the room's list doesn't
    // show: the host's own files have it as shipped, this PC's don't. It's
    // asked about with the rest while the room has that list.
    void noteSentContent(quint64 roomId, const QString& romMd5, const QString& romFile, const QByteArray& manifest);
    struct SentContent
    {
        QList<CustomContent::Item> listed;
        QList<CustomContent::Item> items; // what the list doesn't show
    };
    QHash<quint64, SentContent> m_sentContent;
    // The custom codes and patches this player accepted, by room
    // (CustomContent keys).
    QHash<quint64, QSet<QString>> m_acceptedContent;
    // The room of each match asked to be watched. Entries stay until the connection
    // ends.
    QHash<quint64, LobbyClient::LobbyRoomSummary> m_watchRequests;
    // Matches asked to be watched while their last window was still closing
    // (requestWatch): the room, and whether in a window of its own.
    QHash<quint64, std::pair<quint64, bool>> m_watchOnceClosed;
    // Whether a live replay's settings may be used on this PC.
    LobbyClient::ManifestCheck checkSpectateManifest(quint64 matchId, const QByteArray& manifest) const;
    // ROOM_JOIN with the host's measured ping (-1: none, so the estimate goes
    // as unmeasured).
    void sendRoomJoin(quint64 roomId, const QString& password, quint64 hostId, int measuredPingMs);
    // The last ROOM_JOIN, so a double-click doesn't send a second.
    quint64  m_joinSentRoomId = 0;
    qint64   m_joinSentMs = 0;
    // Ping for a challenge's other player: measured (once the lobby's ping
    // check lands) or the region estimate. -1 when neither.
    int      challengePingMs(const LobbyClient::Challenge& challenge, bool outgoing, bool* estimate) const;
    // Repaints what shows this user's ping outside the room's seats.
    void     refreshPingViews(quint64 userId);
    void     refreshSpectatorRow(quint64 userId);

    QString m_currentRoomGame;
    QString m_currentRoomName; // as the host named it, for the app header
    QString m_currentRoomMd5;
    QString m_currentRoomRegion;
    QString m_currentRoomState;
    QString m_currentRoomHostName;
    int     m_currentRoomDelay      = 2;   // this client's local input delay
    int     m_currentRoomPrediction = 7;
    int     m_livePrediction        = 0;   // window handed to this match's engine
    // The server relays delay and prediction changes while the room is in game
    // (ROOM_STATE "inGameSettings"). Older servers drop them, so the host can't
    // change prediction mid-match there.
    bool    m_serverAcceptsInGameSettings = false;
    int     m_currentRoomPacing     = 0;   // 0 = aggressive, 1 = smooth
    quint64 m_currentRoomHostId     = 0;   // seated host's user id (0 when none)
    quint64 m_currentMatchId        = 0;
    quint64 m_iceWaitingMatchId     = 0;
    qint64  m_iceMatchDeadlineMs    = 0;
    // A match that waits for the game on screen (a live replay, an offline
    // game) to close before it starts.
    quint64 m_gameClosingMatchId    = 0;
    qint64  m_gameClosingDeadlineMs = 0;

    // Seated user ids as of the last ROOM_STATE, used to detect when a *new*
    // player joins (so we can flash/chime). m_roomSeatsSeen suppresses the chime
    // on the first ROOM_STATE after entering a room (those seats aren't "joins").
    QSet<quint64> m_knownSeatedUsers;

    // ── Late join (see the section in the .cpp) ──
    // A port swap runs through the same hand-off, with reseat set and no
    // joiner: only the Host and Player roles, and no settings or game state.
    enum class LateJoinRole { None, Host, Player, Joiner };
    struct LateJoin
    {
        LateJoinRole role = LateJoinRole::None;
        bool reseat = false;                      // a port swap of slotA and slotB
        int slotA = 0;
        int slotB = 0;
        quint64 matchId = 0;
        quint64 admitId = 0;
        int epoch = 0;
        int seats = 0;
        quint64 hostId = 0;
        LobbyClient::LobbyMatchPeer joiner;       // whose client speaks for the PC joining
        QList<LobbyClient::LobbyMatchPeer> joiners; // every player it adds, joiner first
        QList<LobbyClient::LobbyMatchPeer> peers; // roster after the join
        QSet<quint64> left;                       // players who left mid hand-off
        qint64 startedMs = 0;
        int cutFrame = -1;
        qint64 cutSentMs = 0;
        QSet<quint64> awaitingCut;                // host: players yet to stop
        bool stateSent = false;                   // host
        bool cutReported = false;                 // player
        QByteArray manifest;                      // joiner: held until the open game closes
        bool staged = false;                      // joiner: the match's settings are applied
        bool launched = false;                    // joiner
        bool readySent = false;                   // joiner
        qint64 readyMs = 0;                       // joiner, host: when it was ready
        bool stateReceived = false;               // joiner
        bool released = false;                    // left the cut for the new session
        qint64 releasedMs = 0;
    };
    LateJoin m_lateJoin;
    QTimer* m_lateJoinTimer = nullptr;
    // From ROOM_STATE: the running match can take late joiners, and which
    // seated members are outside it and able to join.
    bool m_roomLateJoin = false;
    // From ROOM_STATE "reseat": the host may swap ports in the running match.
    bool m_roomReseat = false;
    // Host: a port swap was asked for and the server hasn't answered yet.
    bool m_reseatRequested = false;
    // The controller ports the running match emulates: the seats it was sized
    // for, or its highest occupied seat. A port swap stays within them. 0 is
    // not known: no match yet, or its MATCH_BEGIN is still to come.
    int m_matchPorts = 0;
    // Who plays in the running match, as this PC's game has them: the PC
    // each plays through and their port. Late joins and port swaps update it
    // when the game moves to the new session, so a drop reaches the right
    // player and port label whatever the lobby's seats say by then.
    struct MatchSeat
    {
        quint64 peerId = 0;
        int slot = 0;
    };
    QHash<quint64, MatchSeat> m_matchRoster;
    void setMatchRoster(const QList<LobbyClient::LobbyMatchPeer>& peers, const QSet<quint64>& left = {});
    // Host: ask the server to swap two ports in the running match.
    void requestReseat(int fromSlot, int toSlot);
    // This PC's seats once a port swap's roster takes effect; localPlayer is
    // 0 if it isn't in it.
    LobbySeatLayout reseatLayout() const;
    void applyReseatRoster();
    // From ROOM_STATE: the host may start with nobody else seated.
    bool m_canStartAlone = false;
    // From ROOM_STATE "lateJoinEnabled": the host turned late join on. Older
    // servers don't send it; their matches take late joiners whenever every
    // player's client can.
    bool m_roomHasLateJoinOption = false;
    bool m_roomLateJoinEnabled = false;
    // In a match with nobody else in it yet.
    bool m_playingAlone = false;
    int autoFrameDelay() const;
    QSet<quint64> m_outOfMatchUsers;
    // Everyone who has played in the running match, including those who dropped.
    QSet<quint64> m_matchPlayedUsers;
    QSet<quint64> m_lateJoinCapableUsers;

    // From ROOM_STATE "saveData": present when the room has the option.
    bool m_roomHasSaveDataOption = false;
    bool m_roomSaveDataEnabled = false;
    QString m_roomSaveDataLabel;
    QStringList m_roomSaveDataKinds;
    int m_roomSaveDataBytes = 0;
    QString m_roomSaveDataHash;
    QString m_sentSaveDataLabel;       // host: the name last sent for it
    // Seated members whose client can play with save data.
    QSet<quint64> m_saveDataCapableUsers;
    // Host: what the next match starts from.
    std::optional<NetplaySaveChoice> m_hostSaveChoice;
    // From ROOM_STATE: the room takes game options ("gameOptionsOffered"),
    // up to how many, the ones on for the next match or the running one and
    // the preset they make up, and how many options each seated member's
    // client can play with (members missing can't play with any).
    bool m_roomGameOptionsOffered = false;
    int m_roomGameOptionsMax = CoreGameOptionsLegacyMaxOptions;
    // The server keeps an option's param (ROOM_STATE gameOptionParams).
    bool m_roomGameOptionParams = false;
    QList<LobbyClient::LobbyGameOption> m_roomGameOptions;
    LobbyClient::LobbyGameOption m_roomGameOptionsPreset;
    // The host's custom GameShark codes, sent in the same list.
    QList<LobbyClient::LobbyGameOption> m_roomCustomCodes;
    QHash<quint64, int> m_gameOptionsUserMax;
    // The match's save as every player's game agrees on it. Kept after the
    // match, for Save As, until the next one starts.
    std::optional<CoreNetplaySaveData> m_matchSave;
    bool m_matchSaveActive = false;    // a match with save data is running
    bool m_matchSaveChanged = false;   // the game wrote it this match
    qint64 m_matchSaveChangedMs = 0;
    // That match started from the host's current pick: not from a blank save
    // the game settings needed, and nothing else was picked since.
    bool m_matchSaveFromPick = false;
    QString m_keepCopyFile;            // the Save As file kept updated
    bool m_keepCopyEnabled = false;
    bool m_keepCopyFromPick = false;   // the file is the starting save the host picked
    // What the kept file holds, as this client last wrote or picked it. A
    // match only writes to the file when it started from that, or its
    // progress would be replaced with a fresh start's (the next match on the
    // host's pick again, or on a blank save for the game settings).
    std::optional<CoreNetplaySaveData> m_keepCopyHolds;
    // It holds a save of that match, or the one the match started from.
    bool m_keepCopyOfMatch = false;
    bool m_keepCopyThisMatch = false;
    qint64 m_keepCopyWrittenMs = 0;
    QTimer* m_saveDataTimer = nullptr;
    quint64 m_admitRequestedUserId = 0;   // host clicked Add; no answer yet
    // PCs the lobby refused to add for being on another build, in case the
    // versions this client sees didn't tell. Kept while they stay in the room.
    QSet<quint64> m_lateJoinOtherBuild;
    bool m_announcedWaitingSelf = false;
    // When each member's "waiting to join" last went to the overlay, so one
    // who keeps leaving and rejoining the room shows there once in a while.
    QHash<quint64, qint64> m_waitingNoticeMs;
    // Ends our game once we're no longer part of the match (see
    // onMatchWatchTick), so we can be added back instead of playing on alone.
    QTimer* m_matchWatchTimer = nullptr;
    int m_matchWatchEpoch = -1;
    QSet<int> m_matchWatchSeenSlots;   // remotes connected in that session
    QSet<int> m_matchWatchDroppedSlots; // those GekkoNet has dropped since
    void onMatchWatchTick();
    void stopMatchWatch();
    QString m_matchNotice;
    void setMatchNotice(const QString& text);
    QString waitingNotice(const RollbackLagStats& stats, bool lobbyUp) const;
    // Seats are named by who sits in them: a PC with several players has one
    // connection, whose id names only the first of them.
    QString matchPlayerName(int slot, quint64 peerId) const;
    QString lobbyUserName(quint64 userId) const;
    // The build a user's client gave the lobby (empty when unknown).
    QString lobbyClientVersion(quint64 userId) const;
    // The lobby only adds a PC to a running match when it runs the host's
    // build, so these can't be added mid-game (peerId: the PC's own user).
    bool lateJoinOtherBuild(quint64 userId, quint64 peerId) const;
    bool selfOtherBuildThanHost() const;
    // Who a late join adds: "Mira", or "Mira and Sam".
    QString lateJoinNames() const;
    // The banner above a running match while they're added.
    QString lateJoinBanner() const;
    void onAdmitClicked(quint64 userId);
    void launchAsLateJoiner();
    std::vector<LobbyRemotePeer> lateJoinRemotes() const;
    void applyLateJoinRoster();
    void armLateJoinCut();
    bool connectedToLateJoiner() const;
    void finishLateJoin(bool resumed);
    void abortLateJoin(const QString& reason, bool tellOthers);
    void clearMatchSettings();
    bool m_clearSettingsOnClose = false; // after a failed late join whose game was starting
    void refreshAdmitButtons();
    bool          m_roomSeatsSeen = false;

    // Delay Auto is local. Prediction Auto is the host-owned room selection;
    // its Default entry resolves to 7.
    bool    m_delayAuto = true;
    bool    m_predictionAuto = true;
    bool    m_localDelayPublished = false;
    bool    m_liveReplayPreferencePublished = false;

    bool m_awaitingEmulationStart = false;
    bool m_emulationActive        = false;
    bool m_quickMatchActive       = false;
    // Any game open on this PC, a live replay or an offline game included.
    bool m_localGameOpen          = false;

    QMap<QString, CoreRomSettings> m_roms;
    QHash<QString, QString> m_coverPaths; // by MD5; empty when there's no cover
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // ROLLBACKLOBBYDIALOG_HPP
