/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef EMULATIONTHREAD_HPP
#define EMULATIONTHREAD_HPP

#if !defined(_WIN32) && !defined(__APPLE__)
#include <QDBusInterface>
#endif
#include <QStringList>
#include <QSurfaceFormat>
#include <QString>
#include <QThread>

#include <atomic>

enum class VidExtRenderMode
{
    OpenGL  = 0,
    Vulkan  = 1,
    Invalid = 2
};

namespace Thread
{
class EmulationThread : public QThread
{
    Q_OBJECT

  public:
    EmulationThread(QObject *);
    ~EmulationThread(void);

    void SetRomFile(QString);
    void SetDiskFile(QString);
    void SetNetplay(QString address, int port, int player);
    void SetGekkoNetplay(QString remoteAddress, int localPort, int remotePort, int localPlayer, int frameDelay, int predictionWindow);
    // Lobby variant: builds a LOBBY| address carrying N-1 remote peers
    // (one per non-local participant). Each entry in remotePeers is
    // formatted "<slot>,<ip>,<port>". CoreStartEmulation routes this to
    // start_lobby_session which uses GekkoNet's default UDP adapter.
    void SetLobbyNetplay(QStringList remotePeers, int localPort, int localPlayer, int frameDelay, int predictionWindow);

    void run(void) override;

    // the native ID of the thread running the last emulation (0 before one ran)
    quintptr GetNativeThreadId(void) const { return this->nativeThreadId; }

  private:
    std::atomic<quintptr> nativeThreadId{0};
    QString rom;
    QString disk;
    QString address;
    int port   = -1;
    int player = -1;
#ifdef __APPLE__
    // an IOPMAssertionID, 0 is none (kIOPMNullAssertionID); the
    // system headers stay out of this header, they are in the .cpp
    uint32_t powerAssertionId = 0;
#elif !defined(_WIN32)
    uint32_t dbusCookieId = 0;
    QDBusInterface* dbusInterface = nullptr;
#endif

    void resetState(void);
    void inhibitScreensaver(void);
    void uninhibitScreensaver(void);

  signals:
    void on_Emulation_Started(void);
    void on_Emulation_Finished(bool ret, QString error);

    void on_VidExt_SetupOGL(QSurfaceFormat, QThread *);
    void on_VidExt_ResizeWindow(int, int);

    void on_VidExt_Init(VidExtRenderMode);
    void on_VidExt_SetWindowedMode(int, int, int, int);
    void on_VidExt_SetFullscreenMode(int, int, int, int);
    void on_VidExt_SetCaption(QString);
    void on_VidExt_ToggleFS(bool);
    void on_VidExt_Quit(void);
};
} // namespace Thread

#endif // EMULATIONTHREAD_HPP
