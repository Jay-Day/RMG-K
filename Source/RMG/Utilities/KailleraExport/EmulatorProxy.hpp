#pragma once

#include <RMG-Core/Cheats.hpp>
#include <RMG-Core/GameOptions.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

extern "C"
{

typedef void* m64p_handle;
typedef void (*m64p_function)(void);
typedef void (*m64p_frame_callback)(unsigned int frameIndex);

typedef enum
{
    M64TYPE_INT = 1,
    M64TYPE_FLOAT,
    M64TYPE_BOOL,
    M64TYPE_STRING
} m64p_type;

typedef enum
{
    M64MSG_ERROR = 1,
    M64MSG_WARNING,
    M64MSG_INFO,
    M64MSG_STATUS,
    M64MSG_VERBOSE
} m64p_msg_level;

typedef enum
{
    M64ERR_SUCCESS = 0,
    M64ERR_NOT_INIT,
    M64ERR_ALREADY_INIT,
    M64ERR_INCOMPATIBLE,
    M64ERR_INPUT_ASSERT,
    M64ERR_INPUT_INVALID,
    M64ERR_INPUT_NOT_FOUND,
    M64ERR_NO_MEMORY,
    M64ERR_FILES,
    M64ERR_INTERNAL,
    M64ERR_INVALID_STATE,
    M64ERR_PLUGIN_FAIL,
    M64ERR_SYSTEM_FAIL,
    M64ERR_UNSUPPORTED,
    M64ERR_WRONG_TYPE
} m64p_error;

typedef enum
{
    M64PLUGIN_NULL = 0,
    M64PLUGIN_RSP = 1,
    M64PLUGIN_GFX,
    M64PLUGIN_AUDIO,
    M64PLUGIN_INPUT,
    M64PLUGIN_CORE
} m64p_plugin_type;

typedef enum
{
    M64CORE_EMU_STATE = 1,
    M64CORE_VIDEO_MODE,
    M64CORE_SAVESTATE_SLOT,
    M64CORE_SPEED_FACTOR,
    M64CORE_SPEED_LIMITER,
    M64CORE_VIDEO_SIZE,
    M64CORE_AUDIO_VOLUME,
    M64CORE_AUDIO_MUTE,
    M64CORE_INPUT_GAMESHARK,
    M64CORE_STATE_LOADCOMPLETE,
    M64CORE_STATE_SAVECOMPLETE,
    M64CORE_SCREENSHOT_CAPTURED
} m64p_core_param;

typedef enum
{
    M64CMD_NOP = 0,
    M64CMD_ROM_OPEN,
    M64CMD_ROM_CLOSE,
    M64CMD_ROM_GET_HEADER,
    M64CMD_ROM_GET_SETTINGS,
    M64CMD_EXECUTE,
    M64CMD_STOP,
    M64CMD_PAUSE,
    M64CMD_RESUME,
    M64CMD_CORE_STATE_QUERY,
    M64CMD_STATE_LOAD,
    M64CMD_STATE_SAVE,
    M64CMD_STATE_SET_SLOT,
    M64CMD_SEND_SDL_KEYDOWN,
    M64CMD_SEND_SDL_KEYUP,
    M64CMD_SET_FRAME_CALLBACK,
    M64CMD_TAKE_NEXT_SCREENSHOT,
    M64CMD_CORE_STATE_SET,
    M64CMD_READ_SCREEN,
    M64CMD_RESET,
    M64CMD_ADVANCE_FRAME,
    M64CMD_SET_MEDIA_LOADER,
    M64CMD_NETPLAY_INIT,
    M64CMD_NETPLAY_CONTROL_PLAYER,
    M64CMD_NETPLAY_GET_VERSION,
    M64CMD_NETPLAY_CLOSE,
    M64CMD_PIF_OPEN,
    M64CMD_ROM_SET_SETTINGS,
    M64CMD_DISK_OPEN,
    M64CMD_DISK_CLOSE,
    // RMG-K's commands, in m64p_types.h order.
    M64CMD_RUN_FRAMES,
    M64CMD_ROLLBACK_SAVE_STATE,
    M64CMD_ROLLBACK_LOAD_STATE,
    M64CMD_ROLLBACK_FREE_STATE,
    M64CMD_ROLLBACK_SET_INPUT_CALLBACK,
    M64CMD_ROLLBACK_SET_INPUT_PLAYERS,
    M64CMD_ROLLBACK_SET_DETERMINISTIC,
    M64CMD_ROLLBACK_SAMPLE_INPUT,
    M64CMD_ROLLBACK_EXECUTE,
    M64CMD_ROLLBACK_RUN_FRAME,
    M64CMD_ROLLBACK_GET_RUN_FRAME_STATS,
    M64CMD_ROLLBACK_SET_VERBOSE_STATS,
    M64CMD_ROLLBACK_SET_TIMESYNC_SCALE,
    M64CMD_FRAME_OUTPUT_SET,
    M64CMD_ROLLBACK_SET_SAVE_DATA,
    M64CMD_ROLLBACK_GET_SAVE_DATA,
    M64CMD_ROM_PATCH,
    M64CMD_ROLLBACK_DELTA_SAVES,
    M64CMD_ROM_EXTRA_RAM
} m64p_command;

// As in m64p_types.h: the save a replay's match started from.
enum { M64SAVEDATA_KINDS = 3 };
typedef struct
{
    unsigned char* data[M64SAVEDATA_KINDS];
    int            size[M64SAVEDATA_KINDS];
    unsigned int   generation;
} m64p_save_data;

// As in m64p_types.h: the open ROM's settings.
typedef struct
{
    char goodname[256];
    char MD5[33];
    unsigned char savetype;
    unsigned char status;
    unsigned char players;
    unsigned char rumble;
    unsigned char transferpak;
    unsigned char mempak;
    unsigned char biopak;
    unsigned char disableextramem;
    unsigned int countperop;
    unsigned int sidmaduration;
    unsigned int aidmamodifier;
} m64p_rom_settings;

// As in m64p_types.h: a game option's change to the ROM image.
typedef struct
{
    unsigned int         offset;
    unsigned int         size;
    const unsigned char* data;
    const unsigned char* expect;
} m64p_rom_patch;

// As in m64p_types.h: one line of a cheat.
typedef struct
{
    uint32_t address;
    int      value;
} m64p_cheat_code;

typedef enum
{
    M64P_GL_DOUBLEBUFFER = 1,
    M64P_GL_BUFFER_SIZE,
    M64P_GL_DEPTH_SIZE,
    M64P_GL_RED_SIZE,
    M64P_GL_GREEN_SIZE,
    M64P_GL_BLUE_SIZE,
    M64P_GL_ALPHA_SIZE,
    M64P_GL_SWAP_CONTROL,
    M64P_GL_MULTISAMPLEBUFFERS,
    M64P_GL_MULTISAMPLESAMPLES,
    M64P_GL_CONTEXT_MAJOR_VERSION,
    M64P_GL_CONTEXT_MINOR_VERSION,
    M64P_GL_CONTEXT_PROFILE_MASK
} m64p_GLattr;

typedef enum
{
    M64P_GL_CONTEXT_PROFILE_CORE,
    M64P_GL_CONTEXT_PROFILE_COMPATIBILITY,
    M64P_GL_CONTEXT_PROFILE_ES
} m64p_GLContextType;

typedef enum
{
    M64P_RENDER_OPENGL = 0,
    M64P_RENDER_VULKAN
} m64p_render_mode;

typedef struct
{
    unsigned int uiWidth;
    unsigned int uiHeight;
} m64p_2d_size;

typedef struct
{
    unsigned int Functions;
    m64p_error (*VidExtFuncInit)(void);
    m64p_error (*VidExtFuncQuit)(void);
    m64p_error (*VidExtFuncListModes)(m64p_2d_size*, int*);
    m64p_error (*VidExtFuncListRates)(m64p_2d_size, int*, int*);
    m64p_error (*VidExtFuncSetMode)(int, int, int, int, int);
    m64p_error (*VidExtFuncSetModeWithRate)(int, int, int, int, int, int);
    m64p_function (*VidExtFuncGLGetProc)(const char*);
    m64p_error (*VidExtFuncGLSetAttr)(m64p_GLattr, int);
    m64p_error (*VidExtFuncGLGetAttr)(m64p_GLattr, int*);
    m64p_error (*VidExtFuncGLSwapBuf)(void);
    m64p_error (*VidExtFuncSetCaption)(const char*);
    m64p_error (*VidExtFuncToggleFS)(void);
    m64p_error (*VidExtFuncResizeWindow)(int, int);
    uint32_t (*VidExtFuncGLGetDefaultFramebuffer)(void);
    m64p_error (*VidExtFuncInitWithRenderMode)(m64p_render_mode);
    m64p_error (*VidExtFuncVKGetSurface)(void**, void*);
    m64p_error (*VidExtFuncVKGetInstanceExtensions)(const char**[], uint32_t*);
} m64p_video_extension_functions;

typedef void (*ptr_DebugCallback)(void* context, int level, const char* message);
typedef void (*ptr_StateCallback)(void* context, m64p_core_param paramType, int newValue);

struct pif_channel
{
    void* jbd;
    const void* ijbd;
    uint8_t* tx;
    uint8_t* tx_buf;
    uint8_t* rx;
    uint8_t* rx_buf;
};

struct pif
{
    uint8_t* base;
    uint8_t* ram;
    struct pif_channel channels[5];
};

typedef void (*pif_sync_callback_t)(struct pif*);

} // extern "C"

#ifdef _WIN32
#include <windows.h>
typedef HMODULE m64p_dynlib_handle;
#else
typedef void* m64p_dynlib_handle;
#endif

namespace KailleraExport
{

using EmulatorLogCallback = std::function<void(int level, const char* message)>;

struct EmulatorConfig
{
    std::string corePath;
    std::string configDir;
    std::string dataDir;
    std::string gfxPluginPath;
    std::string rspPluginPath;
    std::string inputPluginPath;
    std::string audioPluginPath;
    int renderWidth = 640;
    int renderHeight = 480;
    int msaa = 0;
    int aniso = 0;
    bool verbose = false;
};

void SetEmulatorLogCallback(EmulatorLogCallback callback);

class EmulatorProxy
{
public:
    bool init(const EmulatorConfig& config);
    bool openRom(const std::string& romPath);
    bool attachPlugins();
    void applyDeterministicSettings();
    // Starts the game from the save its match did, in memory only. Each
    // buffer is EEPROM, SRAM, FlashRAM in turn; empty starts that one blank.
    bool setSaveData(const std::vector<std::vector<uint8_t>>& kinds);
    // The open ROM's MD5, as the core and the game options packs name it.
    bool romMd5(std::string& md5);
    // Patches the open ROM the way the replay's game options did, before
    // execute(): offsets in .z64 byte order, all of them or none, and only
    // where the ROM has each patch's expect bytes.
    bool patchRom(const std::vector<CoreGameOptionPatch>& patches);
    // Turns a cheat on for the open ROM, before execute().
    bool addCheat(const std::string& name, const std::vector<CoreCheatCode>& codes);
    // Gives it the RAM past 8 MB those options use, before execute().
    bool setExtraRam(uint32_t bytes);
    // Runs the open ROM on the per-game settings the replay's host had, in
    // place of the ROM database's, before execute().
    bool setRomSettings(int saveType, bool disableExtraMem, bool transferPak, int countPerOp, int siDmaDuration);
    void configureControllersForReplay(int numPlayers);
    // Runs the replay on its match's own controllers (RMG-Core's
    // NetplayControllers.hpp): `ports` of them with `paks` (4 entries), in
    // place of the input plugin's, before execute(). pluggedPorts has a bit for
    // each port with a controller plugged in at the start, 0 for all of them
    // all along (CoreNetplayControllers::PluggedPorts). False when the core
    // can't.
    bool setSessionControllers(int ports, const unsigned char* paks, int pluggedPorts);
    // While it runs, between frames: the port each port's pak began in
    // (session_controllers.h).
    void setSessionPakMap(int map);
    void setPifCallback(pif_sync_callback_t callback);
    // Plays with the interrupt timing of a rollback match, or without it.
    bool setRollbackMatchTiming(bool enabled);
    void setFrameCallback(m64p_frame_callback callback);
    m64p_error execute();
    void stop();
    void readScreen(void* destination, int* width, int* height);
    void shutdown();
    m64p_dynlib_handle getAudioPluginHandle() const;

    using CoreDoCommandFn = m64p_error (*)(m64p_command, int, void*);
    CoreDoCommandFn coreDoCommand = nullptr;
    // While it runs, from the PIF callback at a controller read: the ports
    // plugged in from that read on (session_controllers.h).
    using SetSessionPortsPluggedFn = void (*)(int);
    SetSessionPortsPluggedFn coreSetSessionPortsPlugged = nullptr;

private:
    bool loadCore(const std::string& path);
    bool loadPlugin(const std::string& path, m64p_plugin_type type);
    void detachPlugins();
    void configureGlideN64();
    void disableGlideN64Osd();

    m64p_dynlib_handle m_CoreHandle = nullptr;
    m64p_dynlib_handle m_PluginHandles[4] = {};
    using PluginShutdownFn = m64p_error (*)(void);
    PluginShutdownFn m_PluginShutdowns[4] = {};

    using CoreStartupFn = m64p_error (*)(int, const char*, const char*, void*, ptr_DebugCallback, void*, ptr_StateCallback);
    using CoreShutdownFn = m64p_error (*)(void);
    using CoreAttachPluginFn = m64p_error (*)(m64p_plugin_type, m64p_dynlib_handle);
    using CoreDetachPluginFn = m64p_error (*)(m64p_plugin_type);
    using CoreAddCheatFn = m64p_error (*)(const char*, m64p_cheat_code*, int);
    using CoreOverrideVidExtFn = m64p_error (*)(m64p_video_extension_functions*);
    using ConfigOpenSectionFn = m64p_error (*)(const char*, m64p_handle*);
    using ConfigSetParameterFn = m64p_error (*)(m64p_handle, const char*, m64p_type, const void*);
    using SetRollbackMatchTimingFn = void (*)(int);
    using SetPifSyncCallbackFn = void (*)(pif_sync_callback_t);
    using SetSessionControllersFn = void (*)(int, int, const unsigned char*);
    using SetSessionPakMapFn = int (*)(int);
    using ReadScreen2Fn = void (*)(void* dest, int* width, int* height, int front);

    CoreStartupFn m_CoreStartup = nullptr;
    CoreShutdownFn m_CoreShutdown = nullptr;
    CoreAttachPluginFn m_CoreAttachPlugin = nullptr;
    CoreDetachPluginFn m_CoreDetachPlugin = nullptr;
    CoreAddCheatFn m_CoreAddCheat = nullptr;
    CoreOverrideVidExtFn m_CoreOverrideVidExt = nullptr;
    ConfigOpenSectionFn m_ConfigOpenSection = nullptr;
    ConfigSetParameterFn m_ConfigSetParameter = nullptr;
    SetRollbackMatchTimingFn m_SetRollbackMatchTiming = nullptr;
    SetPifSyncCallbackFn m_SetPifCallback = nullptr;
    SetSessionControllersFn m_SetSessionControllers = nullptr;
    SetSessionPakMapFn m_SetSessionPakMap = nullptr;
    ReadScreen2Fn m_ReadScreen2 = nullptr;

    bool m_RomOpen = false;
    bool m_PluginsAttached = false;
    std::string m_ConfigDir;
    int m_RenderWidth = 640;
    int m_RenderHeight = 480;
    int m_Msaa = 0;
    int m_Aniso = 0;
};

} // namespace KailleraExport
