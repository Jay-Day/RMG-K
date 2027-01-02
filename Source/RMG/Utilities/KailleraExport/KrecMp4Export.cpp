#include "KrecMp4Export.hpp"

#include "ChatOverlay.hpp"
#include "EmulatorProxy.hpp"
#include "FfmpegEncoder.hpp"
#include "FrameCapture.hpp"
#include "KrecParser.hpp"
#include "PifReplay.hpp"
#include "n02_client.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <RMG-Core/Cheats.hpp>
#include <RMG-Core/Compression.hpp>
#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/GameOptions.hpp>
#include <RMG-Core/GameFixes.hpp>
#include <RMG-Core/NetplaySave.hpp>
#include <RMG-Core/NetplayControllers.hpp>
#include <RMG-Core/RomSettings.hpp>
#include <RMG-Core/Settings.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>

#ifdef _WIN32
#include <windows.h>
#define GET_PROC(handle, name) GetProcAddress((HMODULE)(handle), name)
#else
#include <signal.h>
#include <dlfcn.h>
#define GET_PROC(handle, name) dlsym(handle, name)
#endif

namespace KailleraExport
{

namespace
{

struct ReplayExportOptions
{
    std::filesystem::path krecPath;
    std::filesystem::path romPath;
    std::filesystem::path outputPath;
    std::filesystem::path ffmpegPath;
    int renderWidth = 640;
    int renderHeight = 480;
    int crf = 23;
    double fps = 60.0;
    bool includeChat = false;
    bool labelPorts = false;
    bool verbose = false;
};

using AudioCaptureSetOutputFn = void (*)(const char*);
using AudioCaptureGetFrequencyFn = unsigned int (*)(void);
using AudioCaptureGetBytesWrittenFn = unsigned long long (*)(void);

static constexpr const char* kExportKrecOption = "export-krec";
static constexpr const char* kExportRomOption = "export-rom";
static constexpr const char* kExportOutputOption = "export-output";
static constexpr const char* kExportFfmpegOption = "export-ffmpeg";
static constexpr const char* kExportWidthOption = "export-width";
static constexpr const char* kExportHeightOption = "export-height";
static constexpr const char* kExportChatOption = "export-chat";
static constexpr const char* kExportLabelPortsOption = "export-label-ports";
static constexpr const char* kExportVerboseOption = "export-verbose";

static void printExportError(const std::string& message)
{
    fprintf(stderr, "Replay export failed: %s\n", message.c_str());
}

static bool copyFileIfPresent(const std::filesystem::path& source, const std::filesystem::path& target)
{
    std::error_code errorCode;
    if (!std::filesystem::exists(source, errorCode))
    {
        return false;
    }

    std::filesystem::create_directories(target.parent_path(), errorCode);
    std::filesystem::copy_file(
        source,
        target,
        std::filesystem::copy_options::overwrite_existing,
        errorCode);
    return !errorCode;
}

static void prepareConfigDirectory(const std::filesystem::path& configDirectory)
{
    const std::filesystem::path userConfigDirectory = CoreGetUserConfigDirectory();
    const std::filesystem::path sharedDataDirectory = CoreGetSharedDataDirectory();

    copyFileIfPresent(sharedDataDirectory / "mupen64plus.ini", configDirectory / "mupen64plus.ini");

    const bool copiedPrimary =
        copyFileIfPresent(userConfigDirectory / "GLideN64.ini", configDirectory / "GLideN64.ini") ||
        copyFileIfPresent(sharedDataDirectory / "GLideN64.ini", configDirectory / "GLideN64.ini");

    const bool copiedCustom =
        copyFileIfPresent(userConfigDirectory / "GLideN64.custom.ini", configDirectory / "GLideN64.custom.ini") ||
        copyFileIfPresent(sharedDataDirectory / "GLideN64.custom.ini", configDirectory / "GLideN64.custom.ini");

    if (!copiedPrimary && copiedCustom)
    {
        copyFileIfPresent(configDirectory / "GLideN64.custom.ini", configDirectory / "GLideN64.ini");
    }
    if (!copiedCustom && copiedPrimary)
    {
        copyFileIfPresent(configDirectory / "GLideN64.ini", configDirectory / "GLideN64.custom.ini");
    }
}

static std::filesystem::path resolveFfmpegPath(const QCommandLineParser& parser)
{
    if (parser.isSet(kExportFfmpegOption))
    {
        return std::filesystem::path(parser.value(kExportFfmpegOption).toStdString());
    }

#ifdef _WIN32
    const QString applicationDirectory = QCoreApplication::applicationDirPath();
    const QString localFfmpeg = QDir(applicationDirectory).filePath("ffmpeg.exe");
    if (QFileInfo::exists(localFfmpeg))
    {
        return std::filesystem::path(localFfmpeg.toStdString());
    }

    const QString savedFfmpeg =
        QString::fromStdString(CoreSettingsGetStringValue(SettingsID::Kaillera_FfmpegPath));
    if (!savedFfmpeg.isEmpty() && QFileInfo::exists(savedFfmpeg))
    {
        return std::filesystem::path(savedFfmpeg.toStdString());
    }
#endif

    const QString foundExecutable = QStandardPaths::findExecutable("ffmpeg");
    if (!foundExecutable.isEmpty())
    {
        return std::filesystem::path(foundExecutable.toStdString());
    }

#ifdef __APPLE__
    // an app started from Finder doesn't get the shell's PATH
    const QString homebrewExecutable = QStandardPaths::findExecutable("ffmpeg", {"/opt/homebrew/bin", "/usr/local/bin"});
    if (!homebrewExecutable.isEmpty())
    {
        return std::filesystem::path(homebrewExecutable.toStdString());
    }
#endif

#ifdef _WIN32
    const QString foundExecutableExe = QStandardPaths::findExecutable("ffmpeg.exe");
    if (!foundExecutableExe.isEmpty())
    {
        return std::filesystem::path(foundExecutableExe.toStdString());
    }
#endif

    return {};
}

static bool parseOptions(const QCommandLineParser& parser,
                         ReplayExportOptions& outOptions,
                         std::string* errorMessage)
{
    const QString krecValue = parser.value(kExportKrecOption);
    const QString romValue = parser.value(kExportRomOption);
    const QString outputValue = parser.value(kExportOutputOption);

    if (krecValue.isEmpty() || romValue.isEmpty() || outputValue.isEmpty())
    {
        if (errorMessage != nullptr)
        {
            *errorMessage = "Missing replay export arguments";
        }
        return false;
    }

    outOptions.krecPath = std::filesystem::path(krecValue.toStdString());
    outOptions.romPath = std::filesystem::path(romValue.toStdString());
    outOptions.outputPath = std::filesystem::path(outputValue.toStdString());
    outOptions.ffmpegPath = resolveFfmpegPath(parser);
    outOptions.includeChat = parser.isSet(kExportChatOption);
    outOptions.labelPorts = parser.isSet(kExportLabelPortsOption);
    outOptions.verbose = parser.isSet(kExportVerboseOption);

    bool widthOk = true;
    bool heightOk = true;
    if (parser.isSet(kExportWidthOption))
    {
        outOptions.renderWidth = parser.value(kExportWidthOption).toInt(&widthOk);
    }
    if (parser.isSet(kExportHeightOption))
    {
        outOptions.renderHeight = parser.value(kExportHeightOption).toInt(&heightOk);
    }
    if (!widthOk || !heightOk ||
        outOptions.renderWidth < 320 || outOptions.renderHeight < 240 ||
        (outOptions.renderWidth % 2) != 0 || (outOptions.renderHeight % 2) != 0)
    {
        if (errorMessage != nullptr)
        {
            *errorMessage = "Invalid replay export resolution";
        }
        return false;
    }

    if (outOptions.ffmpegPath.empty())
    {
        if (errorMessage != nullptr)
        {
#ifdef _WIN32
            *errorMessage = "FFmpeg was not found. Install FFmpeg or place ffmpeg.exe next to RMG-K.exe.";
#elif defined(__APPLE__)
            *errorMessage = "ffmpeg was not found. Install it with Homebrew: brew install ffmpeg";
#else
            *errorMessage = "ffmpeg was not found. Install ffmpeg in your distribution packages.";
#endif
        }
        return false;
    }

    return true;
}

static std::filesystem::path getPluginPath(const char* category, const char* fileName)
{
    std::filesystem::path pluginDirectory = CoreGetPluginDirectory();
    pluginDirectory /= category;
    pluginDirectory /= fileName;
    return pluginDirectory;
}

static bool requireExistingFile(const std::filesystem::path& path,
                                const char* label,
                                std::string* errorMessage)
{
    std::error_code errorCode;
    if (std::filesystem::exists(path, errorCode))
    {
        return true;
    }

    if (errorMessage != nullptr)
    {
        *errorMessage = std::string("Missing ") + label + ": " + path.string();
    }
    return false;
}

static void removeFileIfPresent(const std::filesystem::path& path)
{
    std::error_code errorCode;
    std::filesystem::remove(path, errorCode);
}

static bool runReplayExport(const ReplayExportOptions& options, std::string* errorMessage)
{
    const std::filesystem::path outputDirectory = options.outputPath.parent_path();
    if (!outputDirectory.empty())
    {
        std::error_code errorCode;
        std::filesystem::create_directories(outputDirectory, errorCode);
    }

    std::string ffmpegError;
    if (!CheckFfmpegExecutable(options.ffmpegPath.string(), &ffmpegError))
    {
        if (errorMessage != nullptr)
        {
            *errorMessage = ffmpegError;
        }
        return false;
    }

    KrecData krecData;
    if (!ParseKrecFile(options.krecPath, krecData, errorMessage))
    {
        return false;
    }

    QTemporaryDir temporaryConfigDirectory;
    if (!temporaryConfigDirectory.isValid())
    {
        if (errorMessage != nullptr)
        {
            *errorMessage = "Failed to create temporary export config directory";
        }
        return false;
    }

    prepareConfigDirectory(std::filesystem::path(temporaryConfigDirectory.path().toStdString()));

#ifdef _WIN32
    const std::string coreLibFileName = "mupen64plus";
    const std::string fileExt = ".dll";
#elif defined(__APPLE__)
    const std::string coreLibFileName = "libmupen64plus";
    const std::string fileExt = ".dylib";
#else
    const std::string coreLibFileName = "libmupen64plus";
    const std::string fileExt = ".so";
#endif

    const std::filesystem::path corePath = CoreGetCoreDirectory() / (coreLibFileName + fileExt);
    const std::filesystem::path inputPluginPath = getPluginPath("Input", ("RMG-Input" + fileExt).c_str());
    const std::filesystem::path rspPluginPath = getPluginPath("RSP", ("mupen64plus-rsp-hle" + fileExt).c_str());
    const std::filesystem::path gfxPluginPath = getPluginPath("GFX", ("mupen64plus-video-GLideN64" + fileExt).c_str());
    const std::filesystem::path audioPluginPath = getPluginPath("Audio", ("RMG-Audio-Capture" + fileExt).c_str());

    const std::filesystem::path dataDirectory = CoreGetSharedDataDirectory();

    if (!requireExistingFile(options.krecPath, "recording", errorMessage) ||
        !requireExistingFile(options.romPath, "ROM", errorMessage) ||
        !requireExistingFile(corePath, "core DLL/lib", errorMessage) ||
        !requireExistingFile(inputPluginPath, "input plugin", errorMessage) ||
        !requireExistingFile(rspPluginPath, "RSP plugin", errorMessage) ||
        !requireExistingFile(gfxPluginPath, "graphics plugin", errorMessage) ||
        !requireExistingFile(audioPluginPath, "audio capture plugin", errorMessage))
    {
        return false;
    }

    EmulatorConfig emulatorConfig;
    emulatorConfig.corePath = corePath.string();
    emulatorConfig.configDir = temporaryConfigDirectory.path().toStdString();
    emulatorConfig.dataDir = dataDirectory.string();
    emulatorConfig.gfxPluginPath = gfxPluginPath.string();
    emulatorConfig.rspPluginPath = rspPluginPath.string();
    emulatorConfig.inputPluginPath = inputPluginPath.string();
    emulatorConfig.audioPluginPath = audioPluginPath.string();
    emulatorConfig.renderWidth = options.renderWidth;
    emulatorConfig.renderHeight = options.renderHeight;
    emulatorConfig.verbose = options.verbose;

    EmulatorProxy emulator;
    if (!emulator.init(emulatorConfig))
    {
        if (errorMessage != nullptr)
        {
            *errorMessage = "Failed to initialize replay export emulator";
        }
        return false;
    }

    auto shutdownGuard = [&emulator]() { emulator.shutdown(); };

    AudioCaptureSetOutputFn setOutputFn = nullptr;
    AudioCaptureGetFrequencyFn getFrequencyFn = nullptr;
    AudioCaptureGetBytesWrittenFn getBytesWrittenFn = nullptr;

    m64p_dynlib_handle audioHandle = emulator.getAudioPluginHandle();
    if (audioHandle != nullptr)
    {
        setOutputFn = reinterpret_cast<AudioCaptureSetOutputFn>(GET_PROC(audioHandle, "audio_capture_set_output"));
        getFrequencyFn = reinterpret_cast<AudioCaptureGetFrequencyFn>(GET_PROC(audioHandle, "audio_capture_get_frequency"));
        getBytesWrittenFn = reinterpret_cast<AudioCaptureGetBytesWrittenFn>(GET_PROC(audioHandle, "audio_capture_get_bytes_written"));
    }

    if (!emulator.openRom(options.romPath.string()))
    {
        shutdownGuard();
        if (errorMessage != nullptr)
        {
            *errorMessage = "Failed to open ROM for replay export";
        }
        return false;
    }

    emulator.configureControllersForReplay(krecData.header.numPlayers);
    if (!emulator.attachPlugins())
    {
        shutdownGuard();
        if (errorMessage != nullptr)
        {
            *errorMessage = "Failed to attach replay export plugins";
        }
        return false;
    }

    emulator.applyDeterministicSettings();

    // A match that started from save data has to replay from it too.
    {
        CoreNetplaySaveData saveData;
        if (!krecData.saveData.empty() &&
            !CoreDeserializeNetplaySaveData(krecData.saveData, saveData))
        {
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = "The replay's save data is damaged";
            }
            return false;
        }
        std::vector<std::vector<uint8_t>> kinds(saveData.Kinds.begin(), saveData.Kinds.end());
        if (!emulator.setSaveData(kinds))
        {
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = "Failed to set the replay's save data";
            }
            return false;
        }
    }

    // On the host's per-game ROM settings, when the match ran on those.
    if (!krecData.romSettings.empty())
    {
        CoreNetplayRomSettings romSettings;
        if (!CoreDeserializeNetplayRomSettings(krecData.romSettings, romSettings) ||
            !emulator.setRomSettings(romSettings.SaveType, romSettings.DisableExtraMem, romSettings.TransferPak,
                                     romSettings.CountPerOp, romSettings.SiDMADuration))
        {
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = "Failed to set the replay's ROM settings";
            }
            return false;
        }
    }

    // On its own controllers, when the match had them: its ports with their
    // paks, or without any when the file has no record.
    if (krecData.sessionControllers)
    {
        CoreNetplayControllers controllers;
        if (!krecData.controllers.empty() &&
            !CoreDeserializeNetplayControllers(krecData.controllers, controllers))
        {
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = "The replay's controllers are damaged";
            }
            return false;
        }
        unsigned char paks[4] = {};
        for (size_t i = 0; i < controllers.Paks.size(); i++)
        {
            paks[i] = static_cast<unsigned char>(controllers.Paks[i]);
        }
        if (!emulator.setSessionControllers(std::clamp(krecData.header.numPlayers, 1, 4), paks))
        {
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = "Failed to set the replay's controllers";
            }
            return false;
        }
    }

    // And with the game options it was played with: by id, made from this
    // client's pack for this ROM.
    {
        CoreNetplayGameOptions gameOptions;
        std::string romMd5;
        if ((!krecData.gameOptions.empty() &&
             !CoreDeserializeNetplayGameOptions(krecData.gameOptions, gameOptions, true)) ||
            (!gameOptions.IsEmpty() &&
             (!emulator.romMd5(romMd5) || !CoreResolveNetplayGameOptions(romMd5, gameOptions, true))))
        {
            const std::string error = !gameOptions.IsEmpty() && romMd5.empty()
                ? "Failed to read the ROM's MD5 for the replay's game options" : CoreGetError();
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = error;
            }
            return false;
        }
        std::vector<CoreGameOptionPatch> patches;
        for (const CoreNetplayGameOption& option : gameOptions.Options)
        {
            patches.insert(patches.end(), option.Patches.begin(), option.Patches.end());
        }
        if (!emulator.patchRom(patches))
        {
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = "The replay's game options don't fit this ROM";
            }
            return false;
        }
        if (!emulator.setExtraRam(gameOptions.ExtraRam))
        {
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = "Failed to set the replay's extra RAM";
            }
            return false;
        }
    }

    // Then its game fixes, as CoreApplyGameFixes does: each where this ROM
    // still has the code it fixes.
    {
        uint32_t gameFixes = 0;
        if (!krecData.gameFixes.empty() && !CoreDeserializeNetplayGameFixes(krecData.gameFixes, gameFixes, true))
        {
            const std::string error = CoreGetError();
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = error;
            }
            return false;
        }
        if (gameFixes != 0)
        {
            for (const CoreGameFix& fix : CoreFindGameFixes(options.romPath, gameFixes))
            {
                emulator.patchRom(fix.Patches);
            }
        }
    }

    // And its host's cheats, as CoreApplyNetplayCheats does: one whose option
    // is missing is left out, as it was in the match.
    {
        std::vector<CoreCheat> cheats;
        std::string error;
        if (!krecData.cheats.empty() && !CoreDeserializeReplayCheats(krecData.cheats, cheats))
        {
            error = CoreGetError();
        }
        // with the limits a match and its playback have
        else if (!CoreSetNetplayCheats(cheats))
        {
            error = CoreGetError();
        }
        std::vector<CoreCheatCode> codes;
        for (const CoreCheat& cheat : cheats)
        {
            if (error.empty() && CoreGetNetplayCheatCodes(cheat, codes) && !emulator.addCheat(cheat.Name, codes))
            {
                error = "Failed to set the replay's cheats";
                break;
            }
        }
        if (!error.empty())
        {
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = error;
            }
            return false;
        }
    }

    // A late joiner's replay starts from the state they joined from. From
    // the file, so bounded before anything is allocated for it.
    std::vector<unsigned char> joinState;
    if (!krecData.joinState.empty())
    {
        uint32_t stateSize = 0;
        if (n02::krecJoinStateSize(krecData.joinState, stateSize))
        {
            joinState.resize(stateSize);
            if (!CoreZlibInflateExact(krecData.joinState.data() + 4, krecData.joinState.size() - 4,
                                      joinState.data(), joinState.size()))
            {
                joinState.clear();
            }
        }
        if (joinState.empty())
        {
            shutdownGuard();
            if (errorMessage != nullptr)
            {
                *errorMessage = "The replay's game state is damaged";
            }
            return false;
        }
        std::string().swap(krecData.joinState);
    }

    const std::filesystem::path tempVideoPath = options.outputPath.string() + ".tmp_v.mp4";
    const std::filesystem::path tempAudioPath = options.outputPath.string() + ".tmp_a.raw";

    if (setOutputFn != nullptr)
    {
        setOutputFn(tempAudioPath.string().c_str());
    }

    FfmpegEncoder encoder;
    FfmpegEncoderConfig encoderConfig;
    encoderConfig.ffmpegPath = options.ffmpegPath.string();
    encoderConfig.outputPath = tempVideoPath.string();
    encoderConfig.videoEncoder.clear();
    encoderConfig.width = options.renderWidth;
    encoderConfig.height = options.renderHeight;
    encoderConfig.fps = options.fps;
    encoderConfig.crf = options.crf;

    // A lobby match's replay needs the interrupt timing the match had.
    if (!emulator.setRollbackMatchTiming(krecData.lobbyMatch))
    {
        shutdownGuard();
        if (errorMessage != nullptr)
        {
            *errorMessage = "The core can't play the replay with its match's timing";
        }
        return false;
    }

    InitializePifReplay(&krecData);
    if (!joinState.empty())
    {
        SetPifReplayJoinState(emulator.coreDoCommand, &joinState);
    }
    emulator.setPifCallback(PifReplayCallback);

    PortLabelConfig portLabelConfig;
    portLabelConfig.enabled = options.labelPorts;
    portLabelConfig.playerCount = krecData.header.numPlayers;
    portLabelConfig.playerNames = krecData.header.playerNames;
    portLabelConfig.changes = krecData.portChanges;

    const bool chatOverlay = options.includeChat && !krecData.chat.empty();
    if (chatOverlay)
    {
        InitializeChatOverlay(krecData.chat, options.fps, portLabelConfig.enabled && portLabelConfig.playerCount > 0);
        fprintf(stderr, "Showing %zu chat lines\n", krecData.chat.size());
    }

    InitializeFrameCapture(&emulator, &encoder, encoderConfig, krecData.totalInputFrames, portLabelConfig, chatOverlay);
    emulator.setFrameCallback(FrameCaptureCallback);

    const m64p_error executeResult = emulator.execute();
    FlushFrameCapture();
    ShutdownChatOverlay();
    encoder.closeEncoder();

    std::string frameCaptureError;
    if (GetFrameCaptureError(&frameCaptureError))
    {
        shutdownGuard();
        if (errorMessage != nullptr)
        {
            *errorMessage = frameCaptureError;
        }
        removeFileIfPresent(tempVideoPath);
        removeFileIfPresent(tempAudioPath);
        return false;
    }

    unsigned int audioFrequency = 33600;
    unsigned long long audioBytes = 0;
    if (getFrequencyFn != nullptr)
    {
        audioFrequency = getFrequencyFn();
    }
    if (getBytesWrittenFn != nullptr)
    {
        audioBytes = getBytesWrittenFn();
    }

    shutdownGuard();

    if (executeResult != M64ERR_SUCCESS || PifReplayJoinStateFailed())
    {
        if (errorMessage != nullptr)
        {
            *errorMessage = PifReplayJoinStateFailed() ? "Couldn't load the game state this replay starts from. "
                                                         "The ROM or RMG-K version is probably different from the players'"
                                                       : "Replay export emulation failed";
        }
        removeFileIfPresent(tempVideoPath);
        removeFileIfPresent(tempAudioPath);
        return false;
    }

    const int capturedFrames = GetCapturedFrameCount();
    if (capturedFrames <= 0)
    {
        if (errorMessage != nullptr)
        {
            *errorMessage = "Replay export did not capture any frames";
        }
        removeFileIfPresent(tempVideoPath);
        removeFileIfPresent(tempAudioPath);
        return false;
    }

    std::error_code errorCode;
    std::filesystem::remove(options.outputPath, errorCode);
    errorCode.clear();

    if (audioBytes > 0)
    {
        std::string muxError;
        if (!MuxVideoAndAudio(options.ffmpegPath.string(),
                              tempVideoPath.string(),
                              tempAudioPath.string(),
                              audioFrequency,
                              audioBytes,
                              capturedFrames,
                              options.fps,
                              options.outputPath.string(),
                              &muxError))
        {
            fprintf(stderr,
                    "Audio mux failed, falling back to video-only MP4: %s\n",
                    muxError.c_str());

            std::filesystem::remove(options.outputPath, errorCode);
            errorCode.clear();
            std::filesystem::rename(tempVideoPath, options.outputPath, errorCode);
            if (errorCode)
            {
                if (errorMessage != nullptr)
                {
                    *errorMessage = "Audio mux failed and video-only fallback could not be saved";
                }
                removeFileIfPresent(tempVideoPath);
                removeFileIfPresent(tempAudioPath);
                return false;
            }
        }
    }
    else
    {
        std::filesystem::rename(tempVideoPath, options.outputPath, errorCode);
        if (errorCode)
        {
            if (errorMessage != nullptr)
            {
                *errorMessage = "Failed to move exported video into place";
            }
            removeFileIfPresent(tempVideoPath);
            removeFileIfPresent(tempAudioPath);
            return false;
        }
    }

    removeFileIfPresent(tempVideoPath);
    removeFileIfPresent(tempAudioPath);

    // the export window tells the user (KailleraPlaybackDialog)
    if (GetPifReplayFrameIndex() < krecData.totalInputFrames)
    {
        fprintf(stderr, "Replay export incomplete: %d of %d inputs\n",
                GetPifReplayFrameIndex(), krecData.totalInputFrames);
    }
    return true;
}

} // namespace

bool IsReplayExportRequested(const QCommandLineParser& parser)
{
    return parser.isSet(kExportKrecOption);
}

int RunReplayExportFromCommandLine(const QCommandLineParser& parser)
{
#ifndef _WIN32
    //Ignore SIGPIPE in export mode to handle errors if the export process fails
    signal(SIGPIPE, SIG_IGN);
#endif

    ReplayExportOptions options;
    std::string errorMessage;
    if (!parseOptions(parser, options, &errorMessage))
    {
        printExportError(errorMessage);
        return 1;
    }

    if (!runReplayExport(options, &errorMessage))
    {
        printExportError(errorMessage);
        return 1;
    }

    fprintf(stderr, "Replay export finished: %s\n", options.outputPath.string().c_str());
    return 0;
}

} // namespace KailleraExport
