/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include <UserInterface/MainWindow.hpp>
#include <UserInterface/WheelGuard.hpp>
#include <Utilities/Translation.hpp>
#include <Utilities/GpuSelect.hpp>
#if defined(NETPLAY)
#include <Utilities/KailleraExport/KrecMp4Export.hpp>
#include <UserInterface/StreamViewer/StreamViewerProtocol.hpp>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#include <hidapi.h>
#include <filesystem>
#include <climits>
#include <cstring>
#endif

#include <QCommandLineParser>
#include <QApplication>
#include <QFile>
#include <QDir>
#include <QHash>
#include <QMutex>
#include <QTranslator>

#include <atomic>
#include <cstring>
#include <iostream>
#include <cstdlib>

#ifdef _WIN32
#include <Windows.h>
#include <Dbghelp.h>
#include <ShObjIdl.h>
#include <wchar.h>
#else
#include <signal.h>
#endif

#include <RMG-Core/Callback.hpp>
#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Core.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/Version.hpp>
#include <RMG-Core/rmgk_matchreport.hpp>

#ifdef SCRIPTING_ENABLED
#include <RMG-Scripting/ScriptManager.hpp>
#include <RMG-Core/ScriptingHooks.hpp>
#include <filesystem>
#endif

#ifdef _WIN32
// Laptops with two GPUs run apps they don't know on the integrated one: ask
// the NVIDIA (Optimus) and AMD (PowerXpress) drivers for the discrete GPU.
extern "C"
{
    __declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001;
    __declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

//
// Local Variables
//

// Set while the log window takes messages: before it's set up, messages
// would queue unlocked in RMG-Core.
static std::atomic<bool> l_ForwardQtMessages = false;

// A warning repeated every frame mustn't flood the log.
static constexpr int l_MaxQtMessageRepeats = 3;
static constexpr int l_MaxQtMessages       = 200;
static QMutex              l_QtMessagesMutex;
static QHash<QString, int> l_QtMessageRepeats;
static int                 l_QtMessagesForwarded = 0;

//
// Local Functions
//

// Qt explains some failures, such as an OpenGL context it couldn't create,
// only in its own warnings, which never reached the log window.
static void forward_qt_message(QtMsgType type, const QMessageLogContext &context, const QString &msg)
{
    if ((type != QtWarningMsg && type != QtCriticalMsg) || !l_ForwardQtMessages)
    {
        return;
    }

    bool lastMessage = false;
    {
        QMutexLocker locker(&l_QtMessagesMutex);
        if (l_QtMessagesForwarded >= l_MaxQtMessages)
        {
            return;
        }

        int& repeats = l_QtMessageRepeats[msg];
        if (repeats >= l_MaxQtMessageRepeats)
        {
            return;
        }
        repeats++;
        lastMessage = (++l_QtMessagesForwarded == l_MaxQtMessages);
    }

    std::string text = "Qt: ";
    if (context.category != nullptr && std::strcmp(context.category, "default") != 0)
    {
        text = std::string("Qt (") + context.category + "): ";
    }
    text += msg.toStdString();

    CoreAddCallbackMessage(type == QtCriticalMsg ? CoreDebugMessageType::Error : CoreDebugMessageType::Warning, text);
    if (lastMessage)
    {
        CoreAddCallbackMessage(CoreDebugMessageType::Warning, "Qt: too many messages, further ones are left out of the log");
    }
}

static void message_handler(QtMsgType type, const QMessageLogContext &context, const QString &msg)
{
    // personally I think that there should be a better
    // way to silence these warnings because I'd rather
    // not change the names of all custom signal/slot implementations,
    // it'd cause the code to be very inconsistent naming-wise
    if (type == QtWarningMsg && msg.startsWith("QMetaObject::connectSlotsByName:"))
    {
        return;
    }

    std::cerr << msg.toStdString() << std::endl;

    forward_qt_message(type, context, msg);
}

#ifdef _WIN32
typedef BOOL (WINAPI* ptr_MiniDumpWriteDump)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                                             PMINIDUMP_EXCEPTION_INFORMATION,
                                             PMINIDUMP_USER_STREAM_INFORMATION,
                                             PMINIDUMP_CALLBACK_INFORMATION);
static void show_error(const char* error)
{
    MessageBoxA(nullptr, error, "RMG Crash Handler", MB_OK | MB_ICONERROR);
}

static LONG WINAPI exception_handler(_EXCEPTION_POINTERS* ExceptionInfo)
{
    HMODULE dbgHelpModule = LoadLibraryA("Dbghelp.dll");
    if (dbgHelpModule == nullptr)
    {
        show_error("Failed to find Dbghelp.dll!");
        return EXCEPTION_CONTINUE_SEARCH;
    }

    ptr_MiniDumpWriteDump miniDumpWriteDump =
        (ptr_MiniDumpWriteDump)GetProcAddress(dbgHelpModule, "MiniDumpWriteDump");
    if (miniDumpWriteDump == nullptr)
    {
        show_error("Failed to retrieve MiniDumpWriteDump from Dbghelp.dll!");
        return EXCEPTION_CONTINUE_SEARCH;
    }

    wchar_t dump_filename[MAX_PATH+1] = {0};
    DWORD filename_len = GetModuleFileNameW(nullptr, dump_filename, MAX_PATH);
    if (filename_len <= 0)
    {
        show_error("Failed to retrieve path of current process!");
        return EXCEPTION_CONTINUE_SEARCH;
    }

    if ((filename_len + 4) > MAX_PATH)
    { // replace .exe with .dmp
        wcscpy((dump_filename + (filename_len - 4)), L".dmp");
    }
    else
    { // append .dmp to .exe
        wcscpy((dump_filename + filename_len), L".dmp");
    }

    HANDLE hDumpFile = CreateFileW(dump_filename, GENERIC_WRITE, FILE_SHARE_WRITE,
                                   nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

    if (hDumpFile != INVALID_HANDLE_VALUE)
    {
        _MINIDUMP_EXCEPTION_INFORMATION exceptionInfo;
        exceptionInfo.ThreadId = GetCurrentThreadId();
        exceptionInfo.ExceptionPointers = ExceptionInfo;
        exceptionInfo.ClientPointers = FALSE;

        BOOL ret = miniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(),
                                     hDumpFile, MiniDumpNormal, &exceptionInfo,
                                     nullptr, nullptr);
        if (!ret)
        {
            show_error("Failed to save minidump file!");
        }
    }

    // we've saved the minidump,
    // now we can crash safely
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
static void signal_handler(int sig)
{
    QGuiApplication::quit();
}
#endif // _WIN32

//
// Exported Functions
//

int main(int argc, char **argv)
{
    // install message handler
    qInstallMessageHandler(message_handler);

#ifdef _WIN32
    // on Windows, to aid with crash debugging
    // we'll install a crash handler and
    // write out a minidump there
    SetUnhandledExceptionFilter(exception_handler);

    // Set AppUserModelID for Windows taskbar grouping
    // This ensures Kaillera dialog windows are grouped with the main RMG-K window
    SetCurrentProcessExplicitAppUserModelID(L"RMG-K.RMG-K");
#else
    // on Linux we need to install signal handlers,
    // so we can exit cleanly when the user presses
    // i.e control+c
    signal(SIGINT,  signal_handler);
    signal(SIGTERM, signal_handler);

#ifdef __APPLE__
    // the Vulkan library (MoltenVK or KosmicKrisp) is chosen after
    // CoreInit() in MainWindow::Init(), see Utilities/MacVulkanDriver.cpp

    // on macOS, an OpenGL context can only be shared
    // with contexts of the same profile, and anything
    // newer than OpenGL 2.1 requires a core profile,
    // so ensure every context (including the one Qt
    // uses to composite the OpenGL widget) is a core
    // profile context, and that vsync is disabled
    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setSwapInterval(0);
    format.setMajorVersion(4);
    format.setMinorVersion(1);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setRenderableType(QSurfaceFormat::OpenGL);
    QSurfaceFormat::setDefaultFormat(format);
#else // Linux
    // on Linux, wayland works only on some compositors,
    // it works on KDE plasma and sway (on 2023-07-26),
    // but i.e doesn't work on GNOME wayland or labwc,
    // so to compromise the situation, we'll force xwayland
    // unless RMG_ALLOW_WAYLAND is set to 1, which'll allow wayland
    // as qt platform, so users can experiment with the
    // wayland support themselves
    const char* allow_wayland = std::getenv("RMG_ALLOW_WAYLAND");
    if (allow_wayland == nullptr ||
        std::string(allow_wayland) != "1")
    {
        setenv("QT_QPA_PLATFORM", "xcb", 1);
    }

    // on Linux, Qt on some distributions
    // fails to load libvulkan, so to fix that
    // we'll help out and tell it about libvulkan.so.1,
    // but we wont overwrite the variable value if it
    // already contains one, the user might set it
    // to a custom value themselves
    setenv("QT_VULKAN_LIB", "libvulkan.so.1", 0);

    // laptops with two GPUs start apps on the integrated one,
    // so ask Mesa for the dedicated GPU before anything
    // loads OpenGL or Vulkan
    const std::string gpuSelectMessage = Utilities::PreferDedicatedGpu();

    // ensure the default OpenGL format
    // doesn't have vsync enabled by default,
    // only needed for linux (for now)
    // and ensure OpenGL 3.3 is specified by default (for wayland)
    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setSwapInterval(0);
    format.setMajorVersion(3);
    format.setMinorVersion(3);
    QSurfaceFormat::setDefaultFormat(format);

    // ensure that the desktop file is correctly
    // specified, else the window icon will be
    // the generic wayland icon on wayland
    // this must not be the ID of the original RMG,
    // icon themes (i.e Papirus) have an icon for that
    // which desktops would show instead of ours
    QGuiApplication::setDesktopFileName("io.github.jay_day.RMG_K");
#endif // __APPLE__
#endif // _WIN32

    QApplication app(argc, argv);

#ifdef __APPLE__
    // On macOS hidapi's device manager belongs to the run loop of the thread
    // that first calls hidapi, and crashes a later call once that thread has
    // ended. The raphnet plugin calls it from threads that end, so it's set
    // up here, on the one that stays, and never taken down (see hidapi_done()
    // in UnifiedInputDialog.cpp and the plugin's gcn64_shutdown())
    hid_init();
#endif // __APPLE__

    // the mouse wheel scrolls settings pages
    // instead of changing the fields it passes over
    UserInterface::WheelGuard::Install();

#ifdef PORTABLE_INSTALL
    // only change current directory
    // when we're in portable directory mode
    if (CoreGetPortableDirectoryMode())
    {
        QDir::setCurrent(app.applicationDirPath());
    }
#endif

    QCoreApplication::setApplicationName("RMG-K");
    QCoreApplication::setApplicationVersion(QString::fromStdString(CoreGetVersion()));

#ifdef SCRIPTING_ENABLED
    {
        ScriptingHooks hooks;
        hooks.onFrameUpdate    = [](uint32_t pc) { ScriptManager::GetInstance().OnFrameUpdate(pc); };
        hooks.onPCUpdate       = [](uint32_t pc) { ScriptManager::GetInstance().OnPCUpdate(pc); };
        hooks.onEmulationStop  = []()            { ScriptManager::GetInstance().OnEmulationStop(); };
        hooks.onEmulationPause = []()            { ScriptManager::GetInstance().OnEmulationPause(); };
        hooks.onEmulationResume= []()            { ScriptManager::GetInstance().OnEmulationResume(); };
        CoreSetScriptingHooks(hooks);
    }
#endif

    // setup commandline parser
    QCommandLineParser parser;
    // default options
    parser.addHelpOption();
    parser.addVersionOption();
    // custom options
#ifndef PORTABLE_INSTALL
    QCommandLineOption libPathOption("lib-path", "Changes the path where the libraries are stored", "path");
    QCommandLineOption corePathOption("core-path", "Changes the path where the core library is stored", "path");
    QCommandLineOption pluginPathOption("plugin-path", "Changes the path where the plugins are stored", "path");
    QCommandLineOption sharedDataPathOption("shared-data-path", "Changes the path where the shared data is stored", "path");
    libPathOption.setFlags(QCommandLineOption::HiddenFromHelp);
    corePathOption.setFlags(QCommandLineOption::HiddenFromHelp);
    pluginPathOption.setFlags(QCommandLineOption::HiddenFromHelp);
    sharedDataPathOption.setFlags(QCommandLineOption::HiddenFromHelp);
#endif // PORTABLE_INSTALL
    QCommandLineOption debugMessagesOption({"d", "debug-messages"}, "Prints debug callback messages to stdout");
    QCommandLineOption fullscreenOption({"f", "fullscreen"}, "Launches ROM in fullscreen mode");
    QCommandLineOption noGuiOption({"n", "nogui"}, "Hides GUI elements (menubar, toolbar, statusbar)");
    QCommandLineOption quitAfterEmulationOption({"q", "quit-after-emulation"}, "Quits RMG when emulation has finished");
    QCommandLineOption loadStateSlot("load-state-slot", "Loads save state slot when launching the ROM", "Slot Number");
    QCommandLineOption diskOption("disk", "64DD Disk to open ROM in combination with", "64DD Disk");
#ifdef SCRIPTING_ENABLED
    QCommandLineOption scriptOption("script", "Loads a Lua script file at startup (can be repeated)", "path");
#endif
    QCommandLineOption exportKrecOption("export-krec", "Internal replay export mode: input .krec file", "path");
    QCommandLineOption exportRomOption("export-rom", "Internal replay export mode: input ROM file", "path");
    QCommandLineOption exportOutputOption("export-output", "Internal replay export mode: output MP4 file", "path");
    QCommandLineOption exportFfmpegOption("export-ffmpeg", "Internal replay export mode: FFmpeg executable", "path");
    QCommandLineOption exportWidthOption("export-width", "Internal replay export mode: render width", "pixels");
    QCommandLineOption exportHeightOption("export-height", "Internal replay export mode: render height", "pixels");
    QCommandLineOption exportChatOption("export-chat", "Internal replay export mode: show the recording's chat");
    QCommandLineOption exportLabelPortsOption("export-label-ports", "Internal replay export mode: label controller ports");
    QCommandLineOption exportVerboseOption("export-verbose", "Internal replay export mode: verbose export logging");
    exportKrecOption.setFlags(QCommandLineOption::HiddenFromHelp);
    exportRomOption.setFlags(QCommandLineOption::HiddenFromHelp);
    exportOutputOption.setFlags(QCommandLineOption::HiddenFromHelp);
    exportFfmpegOption.setFlags(QCommandLineOption::HiddenFromHelp);
    exportWidthOption.setFlags(QCommandLineOption::HiddenFromHelp);
    exportHeightOption.setFlags(QCommandLineOption::HiddenFromHelp);
    exportChatOption.setFlags(QCommandLineOption::HiddenFromHelp);
    exportLabelPortsOption.setFlags(QCommandLineOption::HiddenFromHelp);
    exportVerboseOption.setFlags(QCommandLineOption::HiddenFromHelp);
#if defined(NETPLAY)
    // A live replay viewer window, started by the main window's lobby.
    QCommandLineOption streamViewerOption(StreamViewer::kServerOption, "Internal live replay viewer mode: local server name", "name");
    QCommandLineOption streamTokenOption(StreamViewer::kTokenOption, "Internal live replay viewer mode: stream token", "token");
    streamViewerOption.setFlags(QCommandLineOption::HiddenFromHelp);
    streamTokenOption.setFlags(QCommandLineOption::HiddenFromHelp);
#endif

#ifndef PORTABLE_INSTALL
    parser.addOption(libPathOption);
    parser.addOption(corePathOption);
    parser.addOption(pluginPathOption);
    parser.addOption(sharedDataPathOption);
#endif // PORTABLE_INSTALL
    parser.addOption(debugMessagesOption);
    parser.addOption(fullscreenOption);
    parser.addOption(noGuiOption);
    parser.addOption(quitAfterEmulationOption);
    parser.addOption(loadStateSlot);
    parser.addOption(diskOption);
#ifdef SCRIPTING_ENABLED
    parser.addOption(scriptOption);
#endif
    parser.addOption(exportKrecOption);
    parser.addOption(exportRomOption);
    parser.addOption(exportOutputOption);
    parser.addOption(exportFfmpegOption);
    parser.addOption(exportWidthOption);
    parser.addOption(exportHeightOption);
    parser.addOption(exportChatOption);
    parser.addOption(exportLabelPortsOption);
    parser.addOption(exportVerboseOption);
#if defined(NETPLAY)
    parser.addOption(streamViewerOption);
    parser.addOption(streamTokenOption);
#endif
    parser.addPositionalArgument("ROM", "ROM to open");

    // parse arguments
    parser.process(app);

#ifndef PORTABLE_INSTALL
    // set path overrides before initializing
    QString libPathOverride        = parser.value(libPathOption);
    QString corePathOveride        = parser.value(corePathOption);
    QString pluginPathOverride     = parser.value(pluginPathOption);
    QString sharedDataPathOverride = parser.value(sharedDataPathOption);
    if (!libPathOverride.isEmpty())
    {
        CoreSetLibraryPathOverride(libPathOverride.toStdString());
    }
    if (!corePathOveride.isEmpty())
    {
        CoreSetCorePathOverride(corePathOveride.toStdString());
    }
    if (!pluginPathOverride.isEmpty())
    {
        CoreSetPluginPathOverride(pluginPathOverride.toStdString());
    }
    if (!sharedDataPathOverride.isEmpty())
    {
        CoreSetSharedDataPathOverride(sharedDataPathOverride.toStdString());
    }
#endif // PORTABLE_INSTALL

#ifdef SCRIPTING_ENABLED
    const QStringList scripts = parser.values(scriptOption);
    for (const QString& scriptPath : scripts)
    {
        if (!ScriptManager::GetInstance().LoadScript(scriptPath.toStdString()))
        {
            std::cerr << "Failed to load Lua script: " << scriptPath.toStdString() << std::endl;
        }
    }
#endif

    if (parser.isSet(exportKrecOption))
    {
#if defined(NETPLAY)
        return KailleraExport::RunReplayExportFromCommandLine(parser);
#else
        std::cerr << "Replay export is supported only when built with netplay features enabled" << std::endl;
        return 1;
#endif
    }

#if defined(NETPLAY)
    const bool streamViewer = parser.isSet(streamViewerOption);
    if (streamViewer)
    {
        // It shares the main window's config and caches, and writes none of
        // them; set before the core reads (or would write) anything.
        CoreSetUserFilesReadOnly();
    }
#else
    const bool streamViewer = false;
#endif

    if (!CoreInit())
    {
        std::cerr << "CoreInit() Failed: " << CoreGetError() << std::endl;
        return 1;
    }

    // Reports of matches that ended without the program closing normally
    if (!streamViewer)
    {
        CoreMatchReportRecover();
    }

    QTranslator qtTranslator;
    QTranslator applicationTranslator;
    Translation::Install(app, qtTranslator, applicationTranslator);

    int exitCode = 1;
    bool windowInitialized = false;
    {
        UserInterface::MainWindow window;

        // print debug callbacks to stdout if needed
        CoreSetPrintDebugCallback(parser.isSet(debugMessagesOption));

        // specified ROM path to launch
        QStringList args = parser.positionalArguments();

        CoreAddCallbackMessage(CoreDebugMessageType::Info,
                "Initializing on " + QGuiApplication::platformName().toStdString());
#if !defined(_WIN32) && !defined(__APPLE__)
        if (!gpuSelectMessage.empty())
        {
            CoreAddCallbackMessage(CoreDebugMessageType::Info, gpuSelectMessage);
        }
#endif

#if defined(NETPLAY)
        if (streamViewer)
        {
            window.SetStreamViewer(parser.value(streamViewerOption), parser.value(streamTokenOption).toLatin1());
            args.clear();
        }
#endif

        // initialize window (a viewer window lists no ROMs)
        if (window.Init(&app, !parser.isSet(noGuiOption), !args.empty() || streamViewer))
        {
            windowInitialized = true;
            l_ForwardQtMessages = true;

            if (!args.empty())
            {
                bool parsedNumber = false;
                int saveStateSlot = parser.value(loadStateSlot).toInt(&parsedNumber);
                if (parser.value(loadStateSlot).isEmpty() || !parsedNumber ||
                    saveStateSlot < 0 || saveStateSlot > 9)
                {
                    saveStateSlot = -1;
                }

                window.OpenROM(args.at(0), parser.value(diskOption), parser.isSet(fullscreenOption), parser.isSet(quitAfterEmulationOption), saveStateSlot);
            }

            // show window
            window.show();

            exitCode = app.exec();
            l_ForwardQtMessages = false;
        }
    }

    // A viewer window's settings were never its own to keep.
    if (windowInitialized && !streamViewer)
    {
        CoreSettingsSave();
    }
    CoreMatchReportShutdown();
    CoreShutdown();
    return exitCode;
}
