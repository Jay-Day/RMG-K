/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-core - m64p_types.h                                       *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2012 CasualJames                                        *
 *   Copyright (C) 2009 Richard Goedeken                                   *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#if !defined(M64P_TYPES_H)
#define M64P_TYPES_H

/* ----------------------------------------- */
/* Platform-specific stuff                   */
/* ----------------------------------------- */

/* necessary headers */
#include <stdint.h>
#if defined(WIN32)
  #include <windows.h>
#endif

/* DLL handles and function declaration specifiers */
#if defined(WIN32)
  #define IMPORT extern "C" __declspec(dllimport)
  #define EXPORT __declspec(dllexport)
  #define CALL   __cdecl
  typedef HMODULE m64p_dynlib_handle;
#else
  #define IMPORT extern "C"
  #define EXPORT __attribute__((visibility("default")))
  #define CALL
  typedef void * m64p_dynlib_handle;
#endif

/* ----------------------------------------- */
/* Structures and Types for Core library API */
/* ----------------------------------------- */

typedef void * m64p_handle;

/* Generic function pointer returned from osal_dynlib_getproc (and the like)
 * Don't use it directly, cast to proper type before using it.
 */
typedef void (*m64p_function)(void);

typedef void (*m64p_frame_callback)(unsigned int FrameIndex);
typedef void (*m64p_input_callback)(void);
typedef void (*m64p_audio_callback)(void);
typedef void (*m64p_vi_callback)(void);
typedef int (*m64p_rollback_input_callback)(void* values, int size, int players);
typedef struct {
  void *values;
  int size;
  int players;
} m64p_rollback_input_sample;
typedef struct m64p_rollback_run_frame_stats m64p_rollback_run_frame_stats;
typedef struct {
  void *user_data;
  int (*begin_frame)(void *user_data);
  int (*end_frame)(void *user_data);
  /* RMG-K: called by the core from the video plugin rendering callback,
   * immediately before the plugin presents the visible rollback frame. */
  void (*pace_before_present)(void *user_data);
  /* RMG-K: reports detailed timings for the visible emulated frame. */
  void (*visible_frame_complete)(void *user_data,
    const m64p_rollback_run_frame_stats *stats);
  /* RMG-K: enable buffered frontend/core pacing CSV traces. */
  int pacing_trace_enabled;
} m64p_rollback_execute_callbacks;
struct m64p_rollback_run_frame_stats {
  uint64_t total_us;
  uint64_t r4300_us;
  uint64_t vi_us;
  uint64_t new_frame_us;
  uint64_t cheats_us;
  uint64_t pacing_us;
  uint64_t input_us;
  uint64_t pause_us;
  uint64_t netplay_us;
  uint64_t dynarec_recompile_count;
  uint64_t dynarec_recompile_us;
  uint64_t dynarec_invalidate_us;
  uint64_t dynarec_full_invalidate_count;
  uint64_t dynarec_range_invalidate_count;
  uint64_t dynarec_block_invalidate_count;
  uint64_t dynarec_verify_dirty_count;
  uint64_t dynarec_verify_dirty_us;
  uint64_t dynarec_get_addr_count;
  uint64_t dynarec_get_addr_us;
  uint64_t dynarec_get_addr_ht_count;
  uint64_t dynarec_get_addr_32_count;
  uint64_t dynarec_dynamic_linker_count;
  uint64_t dynarec_dynamic_linker_us;
  uint64_t dynarec_dynamic_linker_ds_count;
  uint64_t dynarec_dynamic_linker_ds_us;
  uint64_t cached_code_full_invalidate_count;
  uint64_t cached_code_range_invalidate_count;
  uint64_t interrupt_count;
  uint64_t interrupt_us;
  uint64_t interrupt_max_us;
  uint64_t interrupt_vi_count;
  uint64_t interrupt_vi_us;
  uint64_t interrupt_compare_count;
  uint64_t interrupt_compare_us;
  uint64_t interrupt_check_count;
  uint64_t interrupt_check_us;
  uint64_t interrupt_si_count;
  uint64_t interrupt_si_us;
  uint64_t interrupt_pi_count;
  uint64_t interrupt_pi_us;
  uint64_t interrupt_ai_count;
  uint64_t interrupt_ai_us;
  uint64_t interrupt_sp_count;
  uint64_t interrupt_sp_us;
  uint64_t interrupt_dp_count;
  uint64_t interrupt_dp_us;
  uint64_t interrupt_rsp_dma_count;
  uint64_t interrupt_rsp_dma_us;
  uint64_t interrupt_rsp_task_count;
  uint64_t interrupt_rsp_task_us;
  uint64_t ai_set_frequency_count;
  uint64_t ai_set_frequency_us;
  uint64_t ai_push_samples_count;
  uint64_t ai_push_samples_us;
  uint64_t ai_fifo_pop_count;
  uint64_t ai_fifo_pop_us;
  uint64_t ai_raise_interrupt_count;
  uint64_t ai_raise_interrupt_us;
  uint64_t pif_sync_count;
  uint64_t pif_sync_us;
  uint64_t pif_input_callback_us;
  uint64_t pif_controller_reads;
  uint32_t emumode;
  uint32_t interrupt_max_type;
  uint32_t cp0_count_before;
  uint32_t cp0_count_after;
  uint32_t next_interrupt_before;
  uint32_t next_interrupt_after;
  uint32_t pc_before;
  uint32_t pc_after;
  uint32_t current_frame_before;
  uint32_t current_frame_after;
  uint32_t dynarec_pcaddr_before;
  uint32_t dynarec_pcaddr_after;
  uint32_t cp0_last_addr_before;
  uint32_t cp0_last_addr_after;
  uint32_t load_before_pc;
  uint32_t load_before_cp0_count;
  uint32_t load_before_next_interrupt;
  uint32_t load_before_current_frame;
  uint32_t load_probe_pc;
  uint32_t load_probe_cp0_count;
  uint32_t load_probe_next_interrupt;
  uint32_t load_probe_current_frame;
  uint32_t hidden_begin_pc;
  uint32_t hidden_begin_cp0_count;
  uint32_t hidden_begin_next_interrupt;
  uint32_t hidden_begin_current_frame;
  uint32_t resume_probe_pc;
  uint32_t resume_probe_cp0_count;
  uint32_t resume_probe_next_interrupt;
  uint32_t resume_probe_current_frame;
  int32_t  dynarec_cycle_count_before;
  int32_t  dynarec_cycle_count_after;
  int32_t  dynarec_pending_exception_before;
  int32_t  dynarec_pending_exception_after;
  int32_t  dynarec_stop_before;
  int32_t  dynarec_stop_after;
  int32_t  load_before_cycle_count;
  int32_t  load_before_pending_exception;
  int32_t  load_before_stop;
  int32_t  load_probe_cycle_count;
  int32_t  load_probe_pending_exception;
  int32_t  load_probe_stop;
  int32_t  hidden_begin_cycle_count;
  int32_t  hidden_begin_pending_exception;
  int32_t  hidden_begin_stop;
  int32_t  resume_probe_cycle_count;
  int32_t  resume_probe_pending_exception;
  int32_t  resume_probe_stop;
  int32_t  delay_slot_before;
  int32_t  delay_slot_after;
  int      output_flags;
};

typedef enum {
  M64TYPE_INT = 1,
  M64TYPE_FLOAT,
  M64TYPE_BOOL,
  M64TYPE_STRING
} m64p_type;

typedef enum {
  M64MSG_ERROR = 1,
  M64MSG_WARNING,
  M64MSG_INFO,
  M64MSG_STATUS,
  M64MSG_VERBOSE
} m64p_msg_level;

typedef enum {
  M64ERR_SUCCESS = 0,
  M64ERR_NOT_INIT,        /* Function is disallowed before InitMupen64Plus() is called */
  M64ERR_ALREADY_INIT,    /* InitMupen64Plus() was called twice */
  M64ERR_INCOMPATIBLE,    /* API versions between components are incompatible */
  M64ERR_INPUT_ASSERT,    /* Invalid parameters for function call, such as ParamValue=NULL for GetCoreParameter() */
  M64ERR_INPUT_INVALID,   /* Invalid input data, such as ParamValue="maybe" for SetCoreParameter() to set a BOOL-type value */
  M64ERR_INPUT_NOT_FOUND, /* The input parameter(s) specified a particular item which was not found */
  M64ERR_NO_MEMORY,       /* Memory allocation failed */
  M64ERR_FILES,           /* Error opening, creating, reading, or writing to a file */
  M64ERR_INTERNAL,        /* Internal error (bug) */
  M64ERR_INVALID_STATE,   /* Current program state does not allow operation */
  M64ERR_PLUGIN_FAIL,     /* A plugin function returned a fatal error */
  M64ERR_SYSTEM_FAIL,     /* A system function call, such as an SDL or file operation, failed */
  M64ERR_UNSUPPORTED,     /* Function call is not supported (ie, core not built with debugger) */
  M64ERR_WRONG_TYPE       /* A given input type parameter cannot be used for desired operation */
} m64p_error;

typedef enum {
  M64CAPS_DYNAREC = 1,
  M64CAPS_DEBUGGER = 2,
  M64CAPS_CORE_COMPARE = 4
} m64p_core_caps;

typedef enum {
  M64PLUGIN_NULL = 0,
  M64PLUGIN_RSP = 1,
  M64PLUGIN_GFX,
  M64PLUGIN_AUDIO,
  M64PLUGIN_INPUT,
  M64PLUGIN_CORE
} m64p_plugin_type;

typedef enum {
  M64EMU_STOPPED = 1,
  M64EMU_RUNNING,
  M64EMU_PAUSED
} m64p_emu_state;

typedef enum {
  M64VIDEO_NONE = 1,
  M64VIDEO_WINDOWED,
  M64VIDEO_FULLSCREEN
} m64p_video_mode;

typedef enum {
  M64VIDEOFLAG_SUPPORT_RESIZING = 1
} m64p_video_flags;

typedef enum {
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
  M64CORE_SCREENSHOT_CAPTURED,
} m64p_core_param;

typedef enum {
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
  M64CMD_ROM_EXTRA_RAM,
  M64CMD_GET_RDRAM_SIZE,
  M64CMD_GET_SAVE_SOURCE
} m64p_command;

typedef enum {
  M64FRAME_OUTPUT_VIDEO  = 1 << 0,
  M64FRAME_OUTPUT_AUDIO  = 1 << 1,
  M64FRAME_OUTPUT_PACING = 1 << 2,
  M64FRAME_OUTPUT_INPUT  = 1 << 3,
  M64FRAME_OUTPUT_ALL    = M64FRAME_OUTPUT_VIDEO | M64FRAME_OUTPUT_AUDIO | M64FRAME_OUTPUT_PACING | M64FRAME_OUTPUT_INPUT,
  M64FRAME_OUTPUT_NONE   = 0
} m64p_frame_output_flags;

typedef struct {
  unsigned char* buffer;
  int            len;
  int            checksum;
  int            frame;
} m64p_rollback_state;

/* Netplay save data. M64CMD_ROLLBACK_SET_SAVE_DATA before M64CMD_EXECUTE
 * sandboxes the cartridge saves: they start from these bytes, and the game's
 * writes stay in memory instead of reaching the save files. NULL clears it.
 * M64CMD_ROLLBACK_GET_SAVE_DATA copies the running game's saves out. */
typedef enum {
  M64SAVEDATA_EEPROM = 0,
  M64SAVEDATA_SRAM,
  M64SAVEDATA_FLASHRAM,
  M64SAVEDATA_KINDS
} m64p_save_data_kind;

typedef struct {
  /* SET: starting bytes, NULL for a blank (formatted) save.
   * GET: buffers to copy into, NULL to skip that kind. */
  unsigned char* data[M64SAVEDATA_KINDS];
  /* SET: bytes given. GET: in, each buffer's capacity; out, bytes copied. */
  int            size[M64SAVEDATA_KINDS];
  /* GET: counts the game's save writes. Rollback loads restore it, so two
   * reads with the same value on one timeline have the same contents. */
  unsigned int   generation;
} m64p_save_data;

/* Netplay game options. M64CMD_ROM_PATCH, between M64CMD_ROM_OPEN and
 * M64CMD_EXECUTE, writes the ParamInt patches at ParamPtr into the open
 * cartridge ROM image. Offsets count bytes in .z64 (big-endian) order. All
 * of them are checked before any is written: each must lie inside the ROM
 * (else M64ERR_INPUT_INVALID) and, when expect is set, find those bytes
 * there (else M64ERR_INCOMPATIBLE). When a patch changes code that the boot
 * code checksums (0x1000-0x101000), the header's CRC words (0x10-0x17) are
 * updated to match, if they matched before. M64CMD_ROM_OPEN copies the image
 * afresh, so patches last until the ROM is closed. */
typedef struct {
  unsigned int         offset;
  unsigned int         size;
  const unsigned char* data;
  const unsigned char* expect; /* NULL skips the check */
} m64p_rom_patch;

/* Netplay game options. M64CMD_ROM_EXTRA_RAM, between M64CMD_ROM_OPEN and
 * M64CMD_EXECUTE, gives the open ROM ParamInt bytes of RAM past the expansion
 * pak's 8 MB, at 0x80800000: a multiple of 4 KB up to 1 MB (else
 * M64ERR_INPUT_INVALID), or 0 for none. The CPU, cartridge DMA and the RSP
 * reach it; code can't run from it and graphics plugins never see it. Like a
 * patch, it lasts until the ROM is closed. */

typedef struct {
  uint32_t address;
  int      value;
} m64p_cheat_code;

typedef struct {
  /* Frontend-defined callback data. */
  void* cb_data;

  /* Allow the frontend to specify the GB cart ROM file to load
   * cb_data: points to frontend-defined callback data.
   * controller_num: (0-3) tell the frontend which controller is about to load a GB cart
   * Returns a NULL-terminated string owned by the core specifying the GB cart ROM filename to load.
   * Empty or NULL string results in no GB cart being loaded (eg. empty transferpak).
   */
  char* (*get_gb_cart_rom)(void* cb_data, int controller_num);

  /* Allow the frontend to specify the GB cart RAM file to load
   * cb_data: points to frontend-defined callback data.
   * controller_num: (0-3) tell the frontend which controller is about to load a GB cart
   * Returns a NULL-terminated string owned by the core specifying the GB cart RAM filename to load
   * Empty or NULL string results in the core generating a default save file with empty content.
   */
  char* (*get_gb_cart_ram)(void* cb_data, int controller_num);

  /* Allow the frontend to know what DD IPL ROM region file to load
   * cb_data: points to frontend-defined callback data.
   * region: a region from m64p_system_type
   */
  void (*set_dd_rom_region)(void* cb_data, uint8_t region);

  /* Allow the frontend to specify the DD IPL ROM file to load
   * cb_data: points to frontend-defined callback data.
   * Returns a NULL-terminated string owned by the core specifying the DD IPL ROM filename to load
   * Empty or NULL string results in disabled 64DD.
   */
  char* (*get_dd_rom)(void* cb_data);

  /* Allow the frontend to specify the DD disk file to load
   * cb_data: points to frontend-defined callback data.
   * Returns a NULL-terminated string owned by the core specifying the DD disk filename to load
   * Empty or NULL string results in no DD disk being loaded (eg. empty disk drive).
   */
  char* (*get_dd_disk)(void* cb_data);
} m64p_media_loader;

/* ----------------------------------------- */
/* Structures to hold ROM image information  */
/* ----------------------------------------- */

typedef enum
{
    SYSTEM_NTSC = 0,
    SYSTEM_PAL,
    SYSTEM_MPAL
} m64p_system_type;

typedef enum
{
    SAVETYPE_EEPROM_4K       = 0,
    SAVETYPE_EEPROM_4KB      = 0, // Preserve inaccurate/misleading name
    SAVETYPE_EEPROM_16K      = 1,
    SAVETYPE_EEPROM_16KB     = 1, // Preserve inaccurate/misleading name
    SAVETYPE_SRAM            = 2,
    SAVETYPE_FLASH_RAM       = 3,
    SAVETYPE_CONTROLLER_PAK  = 4,
    SAVETYPE_CONTROLLER_PACK = 4, // Preserve inaccurate/off-brand name
    SAVETYPE_NONE            = 5,
} m64p_rom_save_type;

typedef enum
{
    DDREGION_JAPAN   = 0,
    DDREGION_US      = 1,
    DDREGION_DEV     = 2,
    DDREGION_UNKNOWN = 3,
} m64p_disk_region;

typedef struct
{
   uint8_t  init_PI_BSB_DOM1_LAT_REG;  /* 0x00 */
   uint8_t  init_PI_BSB_DOM1_PGS_REG;  /* 0x01 */
   uint8_t  init_PI_BSB_DOM1_PWD_REG;  /* 0x02 */
   uint8_t  init_PI_BSB_DOM1_PGS_REG2; /* 0x03 */
   uint32_t ClockRate;                 /* 0x04 */
   uint32_t PC;                        /* 0x08 */
   uint32_t Release;                   /* 0x0C */
   uint32_t CRC1;                      /* 0x10 */
   uint32_t CRC2;                      /* 0x14 */
   uint32_t Unknown[2];                /* 0x18 */
   uint8_t  Name[20];                  /* 0x20 */
   uint32_t unknown;                   /* 0x34 */
   uint32_t Manufacturer_ID;           /* 0x38 */
   uint16_t Cartridge_ID;              /* 0x3C - Game serial number  */
   uint8_t  Country_code;              /* 0x3E */
   uint8_t  Version;                   /* 0x3F */
} m64p_rom_header;

typedef struct
{
   char goodname[256];
   char MD5[33];
   unsigned char savetype;
   unsigned char status;  /* Rom status on a scale from 0-5. */
   unsigned char players; /* Local players 0-4, 2/3/4 way Netplay indicated by 5/6/7. */
   unsigned char rumble;  /* 0 - No, 1 - Yes boolean for rumble support. */
   unsigned char transferpak; /* 0 - No, 1 - Yes boolean for transfer pak support. */
   unsigned char mempak; /* 0 - No, 1 - Yes boolean for memory pak support. */
   unsigned char biopak; /* 0 - No, 1 - Yes boolean for bio pak support. */
   unsigned char disableextramem; /* 0 - No, 1 - Yes boolean for disabling 4MB expansion RAM pack */
   unsigned int countperop; /* Number of CPU cycles per instruction. */
   unsigned int sidmaduration; /* Default SI DMA duration */
   unsigned int aidmamodifier; /* Percentage modifier for AI DMA duration */
} m64p_rom_settings;

/* ----------------------------------------- */
/* Structures and Types for the Debugger     */
/* ----------------------------------------- */

typedef enum {
  M64P_DBG_RUN_STATE = 1,
  M64P_DBG_PREVIOUS_PC,
  M64P_DBG_NUM_BREAKPOINTS,
  M64P_DBG_CPU_DYNACORE,
  M64P_DBG_CPU_NEXT_INTERRUPT
} m64p_dbg_state;

typedef enum {
  M64P_DBG_RUNSTATE_PAUSED = 0,
  M64P_DBG_RUNSTATE_STEPPING,
  M64P_DBG_RUNSTATE_RUNNING
} m64p_dbg_runstate;

typedef enum {
  M64P_DBG_MEM_TYPE = 1,
  M64P_DBG_MEM_FLAGS,
  M64P_DBG_MEM_HAS_RECOMPILED,
  M64P_DBG_MEM_NUM_RECOMPILED,
  M64P_DBG_RECOMP_OPCODE = 16,
  M64P_DBG_RECOMP_ARGS,
  M64P_DBG_RECOMP_ADDR
} m64p_dbg_mem_info;

typedef enum {
  M64P_MEM_NOMEM = 0,
  M64P_MEM_NOTHING,
  M64P_MEM_RDRAM,
  M64P_MEM_RDRAMREG,
  M64P_MEM_RSPMEM,
  M64P_MEM_RSPREG,
  M64P_MEM_RSP,
  M64P_MEM_DP,
  M64P_MEM_DPS,
  M64P_MEM_VI,
  M64P_MEM_AI,
  M64P_MEM_PI,
  M64P_MEM_RI,
  M64P_MEM_SI,
  M64P_MEM_FLASHRAMSTAT,
  M64P_MEM_ROM,
  M64P_MEM_PIF,
  M64P_MEM_MI,
  M64P_MEM_BREAKPOINT
} m64p_dbg_mem_type;

typedef enum {
  M64P_MEM_FLAG_READABLE = 0x01,
  M64P_MEM_FLAG_WRITABLE = 0x02,
  M64P_MEM_FLAG_READABLE_EMUONLY = 0x04,  /* the EMUONLY flags signify that emulated code can read/write here, but debugger cannot */
  M64P_MEM_FLAG_WRITABLE_EMUONLY = 0x08
} m64p_dbg_mem_flags;

typedef enum {
  M64P_DBG_PTR_RDRAM = 1,
  M64P_DBG_PTR_PI_REG,
  M64P_DBG_PTR_SI_REG,
  M64P_DBG_PTR_VI_REG,
  M64P_DBG_PTR_RI_REG,
  M64P_DBG_PTR_AI_REG
} m64p_dbg_memptr_type;

typedef enum {
  M64P_CPU_PC = 1,
  M64P_CPU_REG_REG,
  M64P_CPU_REG_HI,
  M64P_CPU_REG_LO,
  M64P_CPU_REG_COP0,
  M64P_CPU_REG_COP1_DOUBLE_PTR,
  M64P_CPU_REG_COP1_SIMPLE_PTR,
  M64P_CPU_REG_COP1_FGR_64,
  M64P_CPU_TLB
} m64p_dbg_cpu_data;

typedef enum {
  M64P_BKP_CMD_ADD_ADDR = 1,
  M64P_BKP_CMD_ADD_STRUCT,
  M64P_BKP_CMD_REPLACE,
  M64P_BKP_CMD_REMOVE_ADDR,
  M64P_BKP_CMD_REMOVE_IDX,
  M64P_BKP_CMD_ENABLE,
  M64P_BKP_CMD_DISABLE,
  M64P_BKP_CMD_CHECK
} m64p_dbg_bkp_command;

#define M64P_MEM_INVALID        0xFFFFFFFF  /* invalid memory read will return this */

#define BREAKPOINTS_MAX_NUMBER  128

typedef enum {
  M64P_BKP_FLAG_ENABLED = 0x01,
  M64P_BKP_FLAG_READ = 0x02,
  M64P_BKP_FLAG_WRITE = 0x04,
  M64P_BKP_FLAG_EXEC = 0x08,
  M64P_BKP_FLAG_LOG = 0x10 /* Log to the console when this breakpoint hits */
} m64p_dbg_bkp_flags;

#define BPT_CHECK_FLAG(a, b)  ((a.flags & b) == b)
#define BPT_SET_FLAG(a, b)    a.flags = (a.flags | b);
#define BPT_CLEAR_FLAG(a, b)  a.flags = (a.flags & (~b));
#define BPT_TOGGLE_FLAG(a, b) a.flags = (a.flags ^ b);

typedef struct {
  uint32_t     address;
  uint32_t     endaddr;
  unsigned int flags;
} m64p_breakpoint;

/* ------------------------------------------------- */
/* Structures and Types for Core Video Extension API */
/* ------------------------------------------------- */

typedef struct {
  unsigned int uiWidth;
  unsigned int uiHeight;
} m64p_2d_size;

typedef enum {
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

typedef enum {
  M64P_GL_CONTEXT_PROFILE_CORE,
  M64P_GL_CONTEXT_PROFILE_COMPATIBILITY,
  M64P_GL_CONTEXT_PROFILE_ES
} m64p_GLContextType;

typedef enum {
  M64P_RENDER_OPENGL = 0,
  M64P_RENDER_VULKAN
} m64p_render_mode;

typedef struct {
  unsigned int Functions;
  m64p_error    (*VidExtFuncInit)(void);
  m64p_error    (*VidExtFuncQuit)(void);
  m64p_error    (*VidExtFuncListModes)(m64p_2d_size *, int *);
  m64p_error    (*VidExtFuncListRates)(m64p_2d_size, int *, int *);
  m64p_error    (*VidExtFuncSetMode)(int, int, int, int, int);
  m64p_error    (*VidExtFuncSetModeWithRate)(int, int, int, int, int, int);
  m64p_function (*VidExtFuncGLGetProc)(const char*);
  m64p_error    (*VidExtFuncGLSetAttr)(m64p_GLattr, int);
  m64p_error    (*VidExtFuncGLGetAttr)(m64p_GLattr, int *);
  m64p_error    (*VidExtFuncGLSwapBuf)(void);
  m64p_error    (*VidExtFuncSetCaption)(const char *);
  m64p_error    (*VidExtFuncToggleFS)(void);
  m64p_error    (*VidExtFuncResizeWindow)(int, int);
  uint32_t      (*VidExtFuncGLGetDefaultFramebuffer)(void);
  m64p_error    (*VidExtFuncInitWithRenderMode)(m64p_render_mode);
  m64p_error    (*VidExtFuncVKGetSurface)(void**, void*);
  m64p_error    (*VidExtFuncVKGetInstanceExtensions)(const char**[], uint32_t*);
} m64p_video_extension_functions;

#endif /* define M64P_TYPES_H */
