/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef MAINWINDOW_HPP
#define MAINWINDOW_HPP

#include "Thread/EmulationThread.hpp"
#include "MainWindowChrome.hpp"
#include "EventFilter.hpp"
#include "RaphnetWarningPolicy.hpp"
#include "ControllerStartupNotice.hpp"
#include "Callbacks.hpp"

#include <RMG-Core/RollbackNetcode.hpp>

#include "Widget/RomBrowser/RomBrowserWidget.hpp"
#include "Widget/Render/DummyWidget.hpp"
#include "Widget/Render/OGLWidget.hpp"
#include "Widget/Render/VKWidget.hpp"

#include "Dialog/UnifiedInputDialog.hpp"
#ifdef NETPLAY
#include "Dialog/Netplay/NetplaySessionDialog.hpp"
#include "Dialog/Lobby/RollbackLobbyDialog.hpp"
#include "KailleraSessionManager.hpp"
#include "StreamViewer/StreamViewerProtocol.hpp"
#endif // NETPLAY
#include "Dialog/LogDialog.hpp"
#ifdef SCRIPTING_ENABLED
#include "Dialog/ScriptingConsoleDialog.hpp"
#endif
#ifdef DEBUGGER_ENABLED
#include "Dialog/DebuggerDialog.hpp"
#include "Dialog/MemoryViewerDialog.hpp"
#endif

#include <string>
#ifdef UPDATER
#include <QNetworkReply>
#endif // UPDATER
#include <QGuiApplication>
#include <QStackedWidget>
#include <QStringList>
#include <QCloseEvent>
#include <QShowEvent>
#include <QMainWindow>
#include <QMessageBox>
#include <QAction>
#include <QPointer>
#include <QElapsedTimer>
#include <chrono>
#include <deque>

#include "ui_MainWindow.h"

class QTimer;

namespace UserInterface
{
#ifdef NETPLAY
class StreamViewerClient;
#endif // NETPLAY

class MainWindow : public QMainWindow, private Ui::MainWindow
{
    Q_OBJECT

  public:
    MainWindow(void);
    ~MainWindow(void);

    bool Init(QApplication* app, bool showUI, bool launchROM);
    void OpenROM(QString file, QString disk, bool fullscreen, bool quitAfterEmulation, int stateSlot);
    // Where System > Open ROM...'s file dialog starts: the ROM browser's
    // directory when it's set and still there, else nothing (the dialog's
    // own choice, as before).
    static QString OpenRomStartDirectory(void);
#ifdef NETPLAY
    QString ResolveKailleraRomByName(QString gameName);
    // Makes this a live replay viewer window (--stream-viewer): it plays the
    // one stream the main window sends down the named pipe, with a window
    // stripped to watching. Call before Init.
    void SetStreamViewer(const QString& serverName, const QByteArray& token);
#endif

  private:
    void setDebugReplayStatusMessage(const std::string& message);
    void startVerifyDebugReplay(bool withGraphics, bool stress = false);

    Thread::EmulationThread *emulationThread = nullptr;
    RaphnetWarningPolicy raphnetWarningPolicy;
    QPointer<QMessageBox> raphnetWarningBox;
    void checkRaphnetConnection(void);
    void updateControllerConnectionNotice(void);
    bool controllerConnectionNoticeVisible = false;
    ControllerStartupNotice controllerStartupNotice;
    QElapsedTimer controllerNoticeClock;
    QTimer* controllerNoticeTimer = nullptr;
    void setStatusBarMessage(const QString& message);

    CoreCallbacks* coreCallBacks = nullptr;

    QStackedWidget *ui_Widgets                     = nullptr;
    Widget::DummyWidget *ui_Widget_Dummy           = nullptr;
    Widget::OGLWidget   *ui_Widget_OpenGL          = nullptr;
    Widget::VKWidget    *ui_Widget_Vulkan          = nullptr;
    Widget::RomBrowserWidget *ui_Widget_RomBrowser = nullptr;
    EventFilter *ui_EventFilter                    = nullptr;
    InputMethodFilter *ui_InputMethodFilter        = nullptr;
    QLabel *ui_StatusBar_Label                     = nullptr;

    // The header band in the toolbar, the game count and the plugin links
    // in the status bar (MainWindowChrome). A viewer window has none.
    MainHeader *ui_MainHeader                      = nullptr;
    QLabel *ui_StatusBar_GameCount                 = nullptr;
    PluginLinks *ui_PluginLinks                    = nullptr;
    int ui_ChromeStyledDark                        = -1;
    void configureChrome(void);
    // The toolbar the header band sits in (the main window's and a viewer's).
    void configureChromeToolBar(void);
    void applyChromeStyle(void);
    void updatePluginLinks(bool inEmulation);

    // Last played: set when a game of this PC's own starts (not a replay,
    // nor a live replay), recorded once it runs and again when it ends.
    bool    ui_PlayHistoryPending = false;
    QString ui_PlayHistoryMd5;
    // the files it started from, for System > Recent (recorded with it)
    QString ui_PlayHistoryRomFile;
    QString ui_PlayHistoryDiskFile;

    // System > Recent, below Open ROM...: built each time it opens, usable
    // when Open ROM... is
    QMenu* ui_RecentRomsMenu = nullptr;
    void configureRecentRomsMenu(void);
    void fillRecentRomsMenu(void);
    void openRecentRom(const QString& file, const QString& disk);

    QByteArray ui_Geometry;
    bool ui_Geometry_Maximized = false;
    bool ui_Geometry_Saved = false;

    bool ui_HideCursorInEmulation = false;
    bool ui_HideCursorInFullscreenEmulation = false;
#ifdef _WIN32
    // Render widgets of ended emulations, destroyed once the thread that
    // rendered into them has exited: destroying the window while that thread
    // exits can deadlock OpenGL drivers (NVIDIA's DXGI-layered present).
    struct RetiredRenderWidget
    {
        QPointer<QWidget> widget;
        void* thread = nullptr; // HANDLE, signaled when the thread exits
    };
    QList<RetiredRenderWidget> ui_RetiredRenderWidgets;
    QTimer* ui_RetiredRenderWidgetTimer = nullptr;
    void retireRenderWidget(QWidget* widget);
    void destroyRetiredRenderWidgets(void);

    bool ui_ExclusiveFullscreen = false;
    bool ui_DisplayModeChanged  = false;
    std::wstring ui_DisplayModeDevice;
    void restoreDisplayMode(void);
    bool applyExclusiveFullscreen(void);
#else
    bool ui_CompositorBypassed = false;
    void updateCompositorBypass(void);
#endif
    bool ui_NoSwitchToRomBrowser = false;
    bool ui_VidExtForceSetMode   = false;
    bool ui_LaunchInFullscreen   = false;
    bool ui_QuitAfterEmulation   = false;
    bool ui_RefreshRomListAfterEmulation = false;
    int  ui_LoadSaveStateSlot    = -1;

    VidExtRenderMode ui_VidExtRenderMode = VidExtRenderMode::Invalid;

    bool ui_ShowUI        = false;
    bool ui_ShowMenubar   = false;
    bool ui_ShowToolbar   = false;
    bool ui_ShowStatusbar = false;

    bool ui_FocusPausedEmulation = false;
    bool ui_ManuallySavedState  = false;
    bool ui_ManuallyLoadedState = false;
    CoreRollbackState ui_RollbackDebugState;

    bool ui_ForceClose = false;
    bool ui_GraphicsSettingsOpen = false;
    int  ui_EmulationRequest = 0; // counts starts and stops, see stopEmulationThread

    QList<QAction*> ui_Actions;
    bool ui_AddedActions = false;

    QList<QAction*> ui_SlotActions;

    QList<QMessageBox*> ui_MessageBoxList;
    QList<QString> ui_DebugCallbackErrors;

    // Hotkey exclusive QActions
    QAction* action_Audio_IncreaseVolume   = nullptr;
    QAction* action_Audio_DecreaseVolume   = nullptr;
    QAction* action_Audio_IncreaseVolumeFine = nullptr;
    QAction* action_Audio_DecreaseVolumeFine = nullptr;
    QAction* action_Audio_ToggleVolumeMute = nullptr;

    bool ui_SilentUpdateCheck = false;

    int ui_ResetStatusBarTimerId = 0;
    int ui_StatusBarTimerTimeout = 0;

    int ui_FullscreenTimerId = 0;
    int ui_GamesharkButtonTimerId = 0;
    int ui_UpdateSaveStateSlotTimerId = 0;
    int ui_SaveVolumeTimerId = 0;
    int ui_CheckVideoSizeTimerId = 0;
    int ui_RollbackLivePumpTimerId = 0;

    int ui_LoadSaveStateSlotCounter = 0;
    int ui_LoadSaveStateSlotTimerId = -1;

    QString ui_WindowTitle;

    Dialog::LogDialog logDialog;
#ifdef SCRIPTING_ENABLED
    Dialog::ScriptingConsoleDialog* scriptingConsoleDialog = nullptr;
#endif
#ifdef DEBUGGER_ENABLED
    Dialog::DebuggerDialog*      debuggerDialog      = nullptr;
    Dialog::MemoryViewerDialog*  memoryViewerDialog  = nullptr;
#endif
#ifdef NETPLAY
    Dialog::NetplaySessionDialog* netplaySessionDialog = nullptr;
    Dialog::RollbackLobbyDialog* rollbackLobbyDialog = nullptr;
    KailleraSessionManager* kailleraSessionManager = nullptr;
    bool ui_AutoStartNetplayOnStartupPending = false;
    bool ui_NetplayChatInputActive = false;
    QString ui_NetplayChatInput;
    QString ui_NetplayChatPreedit;
    QChar ui_NetplayChatHighSurrogate;
    // True while a rollback *lobby* game is running, so the in-game chat
    // overlay routes through the lobby room chat instead of Kaillera.
    bool ui_LobbyNetplaySession = false;
    bool ui_RollbackLivePumpPending = false;
    bool ui_RollbackLivePumpActive = false;
    bool ui_RollbackNetplayRoomActive = false;
    bool ui_RollbackNetplayLaunchActive = false;
    // Bounds the "stop the old game, retry in 50ms" relaunch loop so a previous
    // emulation that refuses to stop can't spin forever (hung background game).
    int  ui_RollbackRelaunchAttempts = 0;
    // When the last lobby notice (someone waiting to join, joining, ...) went
    // to the overlay. Notices closer together than that are skipped.
    qint64 ui_LobbyOverlayNoticeMs = 0;
    // Tells who a match is waiting for, see showMatchNotice().
    QLabel* ui_MatchNotice = nullptr;
    // Spectating a broadcast match via streaming krec playback (distinct from the
    // lobby *match* flow above — the spectator runs playback, not GekkoNet).
    bool    ui_SpectateActive  = false;
    // Live spectating owns a temporary Kaillera playback session. Cleanup is
    // deferred until emulation stops so callbacks cannot outlive their manager.
    bool    ui_SpectateCleanupPending = false;
    quint64 ui_SpectateMatchId = 0;
    QString ui_SpectateRomFile;      // the match's ROM, matched by MD5 (empty when unknown)
    int     ui_SpectateTimerId = 0;
    bool    ui_SpectateNamesShown = false; // OSD port labels set from krec header

    int     ui_SpectateLiveFrame   = 0;     // broadcaster's live krec frame (fast-forward target)
    bool    ui_SpectateFastForward = false; // true while headless-catching-up to the live edge
    bool    ui_SpectateBuffering = false;   // emulation thread is waiting for a safe input cushion
    qint64  ui_SpectateExpectedOffset = 0;  // next ordered krec byte expected from the server
    bool    ui_SpectateBannerPending = false; // 1 video-on tick to bake the "buffering" banner in before going headless
    // Catch-up loading-bar estimator (reset each time fast-forward engages).
    int     ui_SpectateInitialBehind = 1;   // backlog (frames) when this catch-up started
    double  ui_SpectateCatchupRate   = 0.0; // smoothed gap-closing rate (frames/sec)
    int     ui_SpectateRateLastBehind = 0;  // "behind" at the last rate sample
    qint64  ui_SpectateRateLastMs     = 0;  // wall-clock of the last rate sample
    QString ui_SpectateSavedTitle;          // window title to restore after catch-up (bar lives in the title while headless)
    // What the lobby's Watching strip was last told about this stream.
    int     ui_SpectateReportedState = -1;
    // Lazily creates rollbackLobbyDialog and wires its signals (once).
    void ensureRollbackLobbyDialog();
    // Creates the KailleraSessionManager + callback wiring if absent. Shared by
    // the playback dialog and the lobby spectate path (both drive n02 mode 2).
    void ensureKailleraSessionManager();
    // Lobby spectate lifecycle.
    void stopLobbySpectate();
    void cleanupLobbySpectateSession();
    // Where a live replay comes from: the lobby window, or (in a viewer
    // window) the main window's pipe. These tell it what the shared playback
    // code above did.
    void reportSpectateState(StreamViewer::State state);
    void reportSpectateStopped();
    void reportSpectateError(const QString& title, const QString& text);
    // The catch-up bar: the main window writes it in its title (the overlay
    // can't draw while the game runs headless); a viewer window keeps its
    // title, which the taskbar and capture tools know it by.
    void showSpectateProgress(const QString& text);
    void clearSpectateProgress();
    // The main window's watch's sound, for the lobby's Watching strip.
    void reportSpectateMuted();

    // ── Live replay viewer window (MainWindowStreamViewer.cpp) ──
    StreamViewerClient* ui_StreamViewer = nullptr; // set in a viewer window only
    QString ui_StreamViewerServer;
    QByteArray ui_StreamViewerToken;
    QString ui_StreamViewerTitle;
    // A sound state asked for before the game ran (the main window's start
    // muted, or the switch); the game takes it once its audio is up.
    bool    ui_StreamViewerMutePending = false;
    bool    ui_StreamViewerMuted = false;       // what the Mute button says
    bool    ui_StreamViewerClosing = false;
    QLabel* ui_StreamViewerPage = nullptr;   // what shows before the game, and after it
    QLabel* ui_StreamViewerStatus = nullptr; // the catch-up progress, at the status bar's right
    QAction* action_StreamViewer_Mute = nullptr;
    QAction* action_StreamViewer_Close = nullptr;
    void configureStreamViewerUI(void);
    void connectStreamViewer(void);
    void showStreamViewerPage(const QString& text);
    void updateStreamViewerTitle(void);
    void applyStreamViewerMute(void);
    void setStreamViewerMuted(bool muted);
    void raiseStreamViewer(void);
    // Ends the window: now, or after showing why for a moment.
    void closeStreamViewer(const QString& message = QString());
    struct PendingLocalChatEcho
    {
        QString message;
        std::chrono::steady_clock::time_point time;
    };
    std::deque<PendingLocalChatEcho> ui_PendingLocalChatEchoes;
#endif // NETPLAY

    // A live replay viewer window (see SetStreamViewer); always false
    // without netplay.
    bool isStreamViewer(void) const;

    // Opens the Kaillera launcher; initialTab >= 0 jumps to that tab
    // (0=Server delay, 1=Peer to Peer), -1 uses the persisted last tab.
    // No-op when built without NETPLAY.
    void openNetplayLauncher(int initialTab);

    void closeEvent(QCloseEvent *) Q_DECL_OVERRIDE;

    void initializeUI(bool launchROM);

    void configureUI(QApplication* app, bool showUI);
    void configureTheme(QApplication* app);

    QString getWindowTitle(void);

    void showErrorMessage(QString text, QString details = "", bool force = true);

    void applyAutomaticInputSelection(void);
    bool applyInputPluginSelection(Dialog::UnifiedInputDialog::InputPluginType plugin, bool rememberPreference = false);
    // Each player's controller type from Input settings: one type's own plugin
    // when they're all the same, RMG-Input-Mixed when they differ.
    bool applyInputPlayerTypes(const std::array<Dialog::UnifiedInputDialog::InputPluginType, 4>& types, bool rememberPreference);
    void rememberInputPluginPreference(void);
    // The volume hotkeys: what they set is also what the audio settings show.
    void changeVolume(int step);
    void saveChangedVolume(void);

    void updateUI(bool inEmulation, bool isPaused);

    void storeGeometry(void);
    void loadGeometry(void);

    void initializeEmulationThread(void);
    void connectEmulationThreadSignals(void);
    void launchEmulationThread(QString cartRom, QString address, int port, int player);
    void launchEmulationThread(QString cartRom, QString diskRom = "", bool refreshRomListAfterEmulation = false, int slot = -1, bool netplay = false, bool dragdrop = false);
    bool stopEmulationThread(void);

    QString getSaveStateSlotDateTimeText(QAction* action);
    QString getSaveStateSlotText(QAction* action, int slot);

    int getToolbarSettingAreaFromArea(Qt::ToolBarArea area);
    Qt::ToolBarArea getToolbarAreaFromSettingArea(int value);


    void initializeActions(void);
    void configureActions(void);
    void connectActionSignals(void);
    void updateActions(bool inEmulation, bool isPaused);
    void updateSaveStateSlotActions(bool inEmulation, bool isPaused);

    void addActions(void);
    void removeActions(void);

    bool shouldBlockEmulationPauseForNetplay(void) const;

#ifdef UPDATER
    void checkForUpdates(bool silent, bool force);
#endif // UPDATER

#ifdef NETPLAY
    void showNetplaySessionDialog(QWebSocket* webSocket, QJsonObject json, QString sessionFile);
    QString findRomByName(QString gameName);
    void tryAutoStartNetplayOnStartup(void);
    void refreshKailleraRecordingStorageStatus(bool showStartupWarning);
#endif // NETPLAY
  protected:
    void showEvent(QShowEvent *event) Q_DECL_OVERRIDE;
    void timerEvent(QTimerEvent *event) Q_DECL_OVERRIDE;
    void changeEvent(QEvent *event) Q_DECL_OVERRIDE;

  private slots:
    void on_EventFilter_KeyPressed(QKeyEvent *event);
    void on_EventFilter_KeyReleased(QKeyEvent *event);
    void on_EventFilter_FileDropped(QDropEvent *event);

#ifdef NETPLAY
    bool handleNetplayChatKeyPress(QKeyEvent *event);
    void openNetplayChatPrompt(void);
    void appendNetplayChatText(const QString& text);
    void updateNetplayChatPrompt(void);
    void closeNetplayChatPrompt(void);
    void on_InputMethodFilter_Query(QInputMethodQueryEvent *event);
    void on_InputMethodFilter_Event(QInputMethodEvent *event);
    // /lagstat typed in the in-game chat: the lag report on the overlay.
    void showLagReportOverlay(bool wholeMatch);
    void showMatchNotice(const QString& text);
#endif // NETPLAY

    void on_QGuiApplication_applicationStateChanged(Qt::ApplicationState state);

#ifdef UPDATER
    void on_networkAccessManager_Finished(QNetworkReply *reply);
#endif // UPDATER

    void on_Action_System_OpenRom(void);
    void on_Action_System_OpenCombo(void);
    void on_Action_System_Shutdown(void);
    void on_Action_System_SoftReset(void);
    void on_Action_System_HardReset(void);
    void on_Action_System_Pause(void);
    void on_Action_System_Screenshot(void);
    void on_Action_System_LimitFPS(void);
    void on_Action_System_SpeedFactor(int factor);
    void on_Action_System_SaveState(void);
    void on_Action_System_SaveAs(void);
    void on_Action_System_LoadState(void);
    void on_Action_System_Load(void);
    void on_Action_System_CurrentSaveState(int slot);
    void on_Action_System_Cheats(void);
    void on_Action_System_GSButton(void);
    void on_Action_System_Exit(void);

    void on_Action_Rollback_SaveState(void);
    void on_Action_Rollback_LoadState(void);
    void on_Action_Rollback_StartDebugReplay(void);
    void on_Action_Rollback_VerifyDebugReplay(void);
    void on_Action_Rollback_VerifyDebugReplayWithGraphics(void);
    void on_Action_Rollback_StressDebugReplay(void);
    void on_Action_Rollback_ClientInputReplay(bool checked);

    void on_Action_Settings_Graphics(void);
    void on_Action_Settings_Audio(void);
    void on_Action_Settings_Rsp(void);
    void on_Action_Settings_Input(void);
    // over: the window they open over (null: this one). player: the tab they
    // open on, 0 for Player 1's.
    void showInputSettings(QWidget* over, int player);
    void on_Action_Settings_Settings(void);
    void showSettings(QWidget* over);
    void on_Action_Settings_Plugins(void);

    void on_Action_View_Toolbar(bool checked);
    void on_Action_View_StatusBar(bool checked);
    void on_Action_View_GameList(bool checked);
    void on_Action_View_GameGrid(bool checked);
    void on_Action_View_UniformSize(bool checked);
    void on_Action_View_Fullscreen(void);
    void on_Action_View_RefreshRoms(void);
    void on_Action_View_ClearRomCache(void);
    void on_Action_View_Log(void);
#ifdef SCRIPTING_ENABLED
    void on_Action_View_ScriptingConsole(void);
#endif
#ifdef DEBUGGER_ENABLED
    void createDebuggerWindows(void);
    void on_Action_View_Debugger(void);
    void on_Action_View_MemoryViewer(void);
#endif
    void on_Action_View_Search(void);

    void on_Action_Netplay_CreateSession(void);
    void on_Action_Netplay_BrowseSessions(void);
    void on_Action_Netplay_P2P(void);
    void on_Action_Netplay_LegacyServer(void);
    void on_Action_Netplay_ViewSession(void);
    void on_Action_Rollback_Lobby(void);

#ifdef NETPLAY
    void on_Kaillera_GameStarted(QString gameName, int playerNum, int totalPlayers);
    void on_Kaillera_ChatReceived(QString nickname, QString message);
    void on_Lobby_RoomChatReceived(QString nickname, QString message);
    void on_Lobby_SpectatorChatReceived(QString nickname, QString message);
    void on_Kaillera_PlayerDropped(QString nickname, int playerNum);
    void on_Kaillera_GameEnded(void);
    void on_Kaillera_RecordingFileClosed(void);
    void on_Rollback_SessionRequested(QString gameName, QString remoteAddress, int localPort, int remotePort, int localPlayer, int frameDelay, int predictionWindow);
    void on_Lobby_SessionRequested(QString gameName, QString romFile, QStringList remotePeers, int localPort, int localPlayer, int frameDelay, int predictionWindow);
    void on_Lobby_SpectateLaunch(quint64 matchId, QString gameName, QString romPath);
    void on_Lobby_SpectateData(QByteArray bytes, int liveFrame, qint64 offset);
    void on_Lobby_SpectateKeyframe(int frame, QByteArray savestate);
    void on_Lobby_SpectateClosed(QString reason);
    void on_Lobby_LiveReplayViewerCountChanged(int viewerCount);
    void on_RomBrowser_RomListRefreshFinished(bool canceled);
#endif

    void on_Action_Playback(void);

    void on_Action_Help_Github(void);
    void on_Action_Help_About(void);
    void on_Action_Help_Update(void);

    void on_Action_Audio_IncreaseVolume(void);
    void on_Action_Audio_DecreaseVolume(void);
    void on_Action_Audio_IncreaseVolumeFine(void);
    void on_Action_Audio_DecreaseVolumeFine(void);
    void on_Action_Audio_ToggleVolumeMute(void);

    void on_Emulation_Started(void);
    void on_Emulation_Finished(bool ret, QString error);

    void on_RomBrowser_PlayGame(QString file);
    void on_RomBrowser_PlayGameWith(CoreRomType type, QString file);
    void on_RomBrowser_PlayGameWithDisk(QString cartridge, QString disk);
    void on_RomBrowser_PlayGameWithSlot(QString file, int slot);
    void on_RomBrowser_ChangeRomDirectory(void);
    void on_RomBrowser_RomInformation(QString file);
    void on_RomBrowser_EditGameSettings(QString file);
    void on_RomBrowser_EditGameInputSettings(QString file);
    void on_RomBrowser_Cheats(QString file);

    void on_Netplay_PlayGame(QString file, QString address, int port, int player);
    void on_NetplaySessionDialog_rejected(void);

  public slots:

    void on_VidExt_Init(VidExtRenderMode renderMode);
    void on_VidExt_SetupOGL(QSurfaceFormat format, QThread *thread);
    void on_VidExt_SetWindowedMode(int width, int height, int bps, int flags);
    void on_VidExt_SetFullscreenMode(int width, int height, int bps, int flags);
    void on_VidExt_ResizeWindow(int width, int height);
    void on_VidExt_ToggleFS(bool fullscreen);
    void on_VidExt_Quit(void);

    void on_Core_DebugCallback(QList<CoreCallbackMessage> messages);
    void on_Core_StateCallback(CoreStateCallbackType type, int value);
};
} // namespace UserInterface

#endif // MAINWINDOW_HPP
