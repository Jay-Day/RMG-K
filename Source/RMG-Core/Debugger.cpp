/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 * Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#define CORE_INTERNAL
#include "Debugger.hpp"
#include "DebuggerCondition.hpp"
#include "Emulation.hpp"
#include "Library.hpp"

#include "m64p/Api.hpp"
#include "m64p/api/m64p_types.h"
#include "m64p/api/m64p_debugger.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>

typedef m64p_error (*ptr_DebugAttach)(void);
typedef m64p_error (*ptr_DebugSetInstructionFilter)(int (*filter)(unsigned int));

namespace
{

// the core's struct tlb_entry (device/r4300/tlb.h)
struct TlbEntry
{
    short mask;
    unsigned int vpn2;
    char g;
    unsigned char asid;
    unsigned int pfn_even;
    char c_even, d_even, v_even;
    unsigned int pfn_odd;
    char c_odd, d_odd, v_odd;
    char r;
    unsigned int start_even, end_even, phys_even;
    unsigned int start_odd, end_odd, phys_odd;
};

constexpr uint32_t kRdramSize = 0x800000;
constexpr size_t kMaxBreakpoints = 128; // BREAKPOINTS_MAX_NUMBER

struct CoreSymbols
{
    ptr_DebugAttach attach = nullptr;
    ptr_DebugSetInstructionFilter setFilter = nullptr;
    ptr_DebugSetCallbacks setCallbacks = nullptr;
    ptr_DebugSetRunState setRunState = nullptr;
    ptr_DebugGetState getState = nullptr;
    ptr_DebugStep step = nullptr;
    ptr_DebugMemGetPointer memGetPointer = nullptr;
    ptr_DebugMemRead32 read32 = nullptr;
    ptr_DebugMemWrite32 write32 = nullptr;
    ptr_DebugGetCPUDataPtr cpuData = nullptr;
    ptr_DebugBreakpointCommand breakpoint = nullptr;
    ptr_DebugBreakpointTriggeredBy triggeredBy = nullptr;
    bool available = false;
};

const CoreSymbols& symbols(void)
{
    static CoreSymbols s;
    static void* resolvedFor = nullptr;

    void* handle = reinterpret_cast<void*>(m64p::Core.GetHandle());
    if (handle == nullptr || handle == resolvedFor)
    {
        return s;
    }
    resolvedFor = handle;

    auto resolve = [](const char* name) -> void* {
        return reinterpret_cast<void*>(CoreGetLibrarySymbol(m64p::Core.GetHandle(), name));
    };
    s.attach        = (ptr_DebugAttach)resolve("DebugAttach");
    s.setFilter     = (ptr_DebugSetInstructionFilter)resolve("DebugSetInstructionFilter");
    s.setCallbacks  = (ptr_DebugSetCallbacks)resolve("DebugSetCallbacks");
    s.setRunState   = (ptr_DebugSetRunState)resolve("DebugSetRunState");
    s.getState      = (ptr_DebugGetState)resolve("DebugGetState");
    s.step          = (ptr_DebugStep)resolve("DebugStep");
    s.memGetPointer = (ptr_DebugMemGetPointer)resolve("DebugMemGetPointer");
    s.read32        = (ptr_DebugMemRead32)resolve("DebugMemRead32");
    s.write32       = (ptr_DebugMemWrite32)resolve("DebugMemWrite32");
    s.cpuData       = (ptr_DebugGetCPUDataPtr)resolve("DebugGetCPUDataPtr");
    s.breakpoint    = (ptr_DebugBreakpointCommand)resolve("DebugBreakpointCommand");
    s.triggeredBy   = (ptr_DebugBreakpointTriggeredBy)resolve("DebugBreakpointTriggeredBy");
    // DebugAttach only exists in a core built with this debugger
    s.available = s.attach && s.setFilter && s.setCallbacks && s.setRunState && s.getState && s.step &&
                  s.memGetPointer && s.read32 && s.write32 && s.cpuData &&
                  s.breakpoint && s.triggeredBy;
    return s;
}

std::atomic<bool> s_requested{false};
std::atomic<bool> s_active{false};   // the core's debugger is on for this game
std::atomic<bool> s_halted{false};   // the emulation thread waits for a step
std::atomic<bool> s_stopping{false};
// set once the core has built the machine: before that its pointers aren't valid
std::atomic<bool> s_ready{false};
std::atomic<bool> s_allowed{true};
std::atomic<CoreDebugHaltListener> s_listener{nullptr};

std::mutex s_breakpointsMutex;
std::vector<CoreDebugBreakpoint> s_breakpoints;
bool s_suspended = false;
int s_coreBreakpoints = 0; // how many we've put in the core

// register breakpoints, by register number, and as the bits checked before
// every instruction
uint32_t s_registerTypes[CoreDebugRegisterCount] = {};
std::string s_registerConditions[CoreDebugRegisterCount];
// a halt asked for by hand stays, whatever conditions say
std::atomic<bool> s_manual{false};
// set on the emulation thread while it works out a condition
thread_local bool t_evaluating = false;
std::atomic<uint64_t> s_readMask[2], s_writeMask[2];

// The core's memory, breakpoint list and decoded code belong to the emulation
// thread: while it runs, changes are handed to it and made between two
// instructions.
std::mutex s_jobMutex;
std::condition_variable s_jobDone;
std::function<bool()> s_job; // there is only the UI thread to ask for one
bool s_jobResult = false;
std::atomic<bool> s_jobPending{false};
std::atomic<bool> s_applyPending{false};

// where the watchpoints on TLB mapped addresses were last put
std::vector<uint32_t> s_mappedWatches; // s_breakpointsMutex
std::atomic<bool> s_hasMappedWatches{false};
std::atomic<bool> s_tlbWritten{false};

bool gameRunning(void)
{
    return s_ready && m64p::Core.IsHooked() && (CoreIsEmulationRunning() || CoreIsEmulationPaused());
}

// s_breakpointsMutex held
void clearCoreBreakpoints(void)
{
    for (; s_coreBreakpoints > 0; --s_coreBreakpoints)
    {
        symbols().breakpoint(M64P_BKP_CMD_REMOVE_IDX, s_coreBreakpoints - 1, nullptr);
    }
}

// Which registers an instruction reads and writes, a bit per register number.
struct RegisterUse
{
    uint64_t read[2] = {};  // [0]: CPU, hi, lo; [1]: FPU
    uint64_t write[2] = {};
};

RegisterUse registerUse(uint32_t i)
{
    RegisterUse use;
    const uint32_t op = i >> 26, rs = (i >> 21) & 31, rt = (i >> 16) & 31;
    const uint32_t rd = (i >> 11) & 31, sa = (i >> 6) & 31, funct = i & 63;
    auto reads  = [&](uint32_t r) { use.read[0]  |= 1ULL << r; };
    auto writes = [&](uint32_t r) { use.write[0] |= 1ULL << r; };

    if (op == 0x00) // SPECIAL
    {
        if (funct <= 0x03 || funct >= 0x38)        { reads(rt); writes(rd); } // shifts by a constant
        else if (funct == 0x08)                    { reads(rs); }
        else if (funct == 0x09)                    { reads(rs); writes(rd); }
        else if (funct == 0x10)                    { reads(CoreDebugRegisterHi); writes(rd); }
        else if (funct == 0x11)                    { reads(rs); writes(CoreDebugRegisterHi); }
        else if (funct == 0x12)                    { reads(CoreDebugRegisterLo); writes(rd); }
        else if (funct == 0x13)                    { reads(rs); writes(CoreDebugRegisterLo); }
        else if (funct >= 0x18 && funct <= 0x1F)   { reads(rs); reads(rt); writes(CoreDebugRegisterHi); writes(CoreDebugRegisterLo); }
        else if (funct >= 0x30 && funct <= 0x36)   { reads(rs); reads(rt); } // traps
        else if (funct >= 0x04 && funct != 0x0C && funct != 0x0D && funct != 0x0F) { reads(rs); reads(rt); writes(rd); }
    }
    else if (op == 0x01) // REGIMM
    {
        reads(rs);
        if (rt >= 0x10 && rt <= 0x13) writes(31);
    }
    else if (op == 0x03)                                    { writes(31); } // jal
    else if (op == 0x04 || op == 0x05 || op == 0x14 || op == 0x15) { reads(rs); reads(rt); }
    else if (op == 0x06 || op == 0x07 || op == 0x16 || op == 0x17) { reads(rs); }
    else if ((op >= 0x08 && op <= 0x0E) || op == 0x18 || op == 0x19) { reads(rs); writes(rt); }
    else if (op == 0x0F)                                    { writes(rt); }
    else if (op == 0x10) // COP0
    {
        if (rs <= 1) writes(rt);
        else if (rs == 4 || rs == 5) reads(rt);
    }
    else if (op == 0x11) // COP1
    {
        if (rs <= 1)                 { use.read[1] |= 1ULL << rd; writes(rt); }
        else if (rs == 2)            { writes(rt); }
        else if (rs == 4 || rs == 5) { reads(rt); use.write[1] |= 1ULL << rd; }
        else if (rs == 6)            { reads(rt); }
        else if (rs >= 16)           // arithmetic: fs is rd, ft is rt, fd is sa
        {
            use.read[1] |= 1ULL << rd;
            if (funct < 4 || funct >= 48) use.read[1] |= 1ULL << rt;
            if (funct < 48) use.write[1] |= 1ULL << sa;
        }
    }
    else if (op == 0x1A || op == 0x1B || op == 0x22 || op == 0x26) { reads(rs); reads(rt); writes(rt); } // partial loads
    else if ((op >= 0x20 && op <= 0x27) || op == 0x30 || op == 0x34 || op == 0x37) { reads(rs); writes(rt); }
    else if (op == 0x38 || op == 0x3C)                      { reads(rs); reads(rt); writes(rt); } // sc, scd
    else if ((op >= 0x28 && op <= 0x2E) || op == 0x3F)      { reads(rs); reads(rt); }
    else if (op == 0x2F)                                    { reads(rs); }
    else if (op == 0x31 || op == 0x35)                      { reads(rs); use.write[1] |= 1ULL << rt; }
    else if (op == 0x39 || op == 0x3D)                      { reads(rs); use.read[1] |= 1ULL << rt; }

    use.read[0] &= ~1ULL; // zero never changes, and reading it says nothing
    use.write[0] &= ~1ULL;
    return use;
}

// s_breakpointsMutex held
void applyRegisterBreakpoints(void)
{
    uint64_t read[2] = {}, write[2] = {};
    for (int reg = 0; reg < CoreDebugRegisterCount && !s_suspended; reg++)
    {
        const int file = reg < CoreDebugRegisterFpr0 ? 0 : 1;
        const int bit = file == 0 ? reg : reg - CoreDebugRegisterFpr0;
        if (s_registerTypes[reg] & CoreDebugBreakRead)  read[file]  |= 1ULL << bit;
        if (s_registerTypes[reg] & CoreDebugBreakWrite) write[file] |= 1ULL << bit;
    }
    for (int file = 0; file < 2; file++)
    {
        s_readMask[file] = read[file];
        s_writeMask[file] = write[file];
    }
}

bool isMappedWatch(const CoreDebugBreakpoint& bp)
{
    return (bp.types & (CoreDebugBreakRead | CoreDebugBreakWrite)) && (bp.address & 0xC0000000) != 0x80000000;
}

// s_breakpointsMutex held
std::vector<uint32_t> translateMappedWatches(void)
{
    std::vector<uint32_t> result;
    for (const CoreDebugBreakpoint& bp : s_breakpoints)
    {
        if (bp.enabled && isMappedWatch(bp))
        {
            uint32_t physical = 0;
            result.push_back(CoreDebugTranslateAddress(bp.address, false, physical) ? physical : UINT32_MAX);
        }
    }
    return result;
}

// s_breakpointsMutex held, on the emulation thread or while it doesn't run.
// The core keeps one list, so it's rebuilt whole.
void applyBreakpoints(void)
{
    if (!s_active)
    {
        return;
    }
    clearCoreBreakpoints();
    applyRegisterBreakpoints();
    s_mappedWatches = translateMappedWatches();
    s_hasMappedWatches = !s_mappedWatches.empty();
    for (const CoreDebugBreakpoint& bp : s_breakpoints)
    {
        if (!bp.enabled || (s_suspended && bp.owner == CoreDebugBreakOwner::User))
        {
            continue;
        }
        // execution breakpoints match the program counter, watchpoints the
        // physical address of the access
        for (uint32_t type : { CoreDebugBreakExec, CoreDebugBreakRead | CoreDebugBreakWrite })
        {
            if ((bp.types & type) == 0)
            {
                continue;
            }
            m64p_breakpoint core = {};
            core.address = bp.address;
            core.flags = M64P_BKP_FLAG_ENABLED;
            if (type == CoreDebugBreakExec)
            {
                core.flags |= M64P_BKP_FLAG_EXEC;
                core.endaddr = bp.address;
            }
            else
            {
                if (!CoreDebugTranslateAddress(bp.address, false, core.address))
                {
                    continue;
                }
                core.endaddr = core.address + std::max<uint32_t>(bp.length, 1) - 1;
                if (bp.types & CoreDebugBreakRead)  core.flags |= M64P_BKP_FLAG_READ;
                if (bp.types & CoreDebugBreakWrite) core.flags |= M64P_BKP_FLAG_WRITE;
            }
            if (s_coreBreakpoints < (int)kMaxBreakpoints &&
                symbols().breakpoint(M64P_BKP_CMD_ADD_STRUCT, 0, &core) >= 0)
            {
                ++s_coreBreakpoints;
            }
        }
    }
}

// whether the emulation thread is waiting, so that the UI thread may act itself
bool emulationStopped(void)
{
    return s_halted || CoreIsEmulationPaused();
}

// s_breakpointsMutex held, on the UI thread
void updateBreakpoints(void)
{
    if (!s_active || s_stopping)
    {
        return;
    }
    if (emulationStopped())
    {
        applyBreakpoints();
    }
    else
    {
        s_applyPending = true;
    }
}

// on the emulation thread: puts watchpoints back where their pages now are
void remapWatches(void)
{
    if (s_hasMappedWatches)
    {
        std::lock_guard<std::mutex> lock(s_breakpointsMutex);
        if (translateMappedWatches() != s_mappedWatches)
        {
            applyBreakpoints();
        }
    }
}

// on the emulation thread: does what the UI thread has asked for
void processPending(void)
{
    if (s_jobPending)
    {
        std::lock_guard<std::mutex> lock(s_jobMutex);
        if (s_job)
        {
            s_jobResult = s_job();
            s_job = nullptr;
            s_jobPending = false;
            s_jobDone.notify_all();
        }
    }
    if (s_applyPending.exchange(false))
    {
        std::lock_guard<std::mutex> lock(s_breakpointsMutex);
        applyBreakpoints();
    }
}

// From the UI thread. Fails if the emulation thread doesn't get to it in time,
// which happens when it is itself waiting for the UI thread.
bool runOnEmulationThread(const std::function<bool()>& job)
{
    if (emulationStopped())
    {
        return job();
    }
    std::unique_lock<std::mutex> lock(s_jobMutex);
    s_job = job;
    s_jobPending = true;
    const bool done = s_jobDone.wait_for(lock, std::chrono::milliseconds(500), [] { return !s_job; });
    s_job = nullptr;
    s_jobPending = false;
    return done && s_jobResult;
}

// on the emulation thread, before each instruction the game runs freely
int filterInstruction(unsigned int pc)
{
    if (s_stopping)
    {
        return 0;
    }
    processPending();
    if (s_tlbWritten.exchange(false))
    {
        remapWatches();
    }
    // a pause asked for by hand: only this thread stops the game
    if (s_manual)
    {
        return 1;
    }

    const bool registers = s_readMask[0] || s_readMask[1] || s_writeMask[0] || s_writeMask[1];
    uint32_t instruction = 0;
    if ((!registers && !s_hasMappedWatches) || !CoreDebugReadWord(pc, instruction))
    {
        return 0;
    }
    // TLBWI and TLBWR: look again once they have run
    if ((instruction & 0xFE00003F) == 0x42000002 || (instruction & 0xFE00003F) == 0x42000006)
    {
        s_tlbWritten = true;
    }
    const RegisterUse use = registerUse(instruction);
    return ((use.read[0] & s_readMask[0]) | (use.read[1] & s_readMask[1]) |
            (use.write[0] & s_writeMask[0]) | (use.write[1] & s_writeMask[1])) != 0;
}

void onInit(void)
{
    // the core starts halted: run until the user says otherwise
    symbols().setRunState(M64P_DBG_RUNSTATE_RUNNING);
    s_active = true;
    s_ready = true;
    symbols().setFilter(filterInstruction);
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    applyBreakpoints();
}

struct Candidate
{
    std::string condition;
    int reg;        // -1 for a breakpoint on an address
    uint32_t types; // how the register is about to be used
};

// Whether a breakpoint that applies here has a condition that holds. A halt
// that no breakpoint explains stands. Fills in which register brought it about.
bool breakpointWantsHalt(CoreDebugHalt& halt)
{
    uint32_t instruction = 0;
    const bool decoded = halt.types == 0 && CoreDebugReadWord(halt.pc, instruction);
    const RegisterUse use = decoded ? registerUse(instruction) : RegisterUse();

    std::vector<Candidate> candidates;
    {
        std::lock_guard<std::mutex> lock(s_breakpointsMutex);
        for (const CoreDebugBreakpoint& bp : s_breakpoints)
        {
            if (!bp.enabled || (s_suspended && bp.owner == CoreDebugBreakOwner::User))
            {
                continue;
            }
            if (halt.types != 0)
            {
                // the access is within one word
                uint32_t start = 0;
                if ((bp.types & halt.types) && CoreDebugTranslateAddress(bp.address, false, start) &&
                    halt.accessed < start + std::max<uint32_t>(bp.length, 1) && start < (halt.accessed & ~3u) + 4)
                {
                    candidates.push_back({ bp.condition, -1, 0 });
                }
            }
            else if ((bp.types & CoreDebugBreakExec) && bp.address == halt.pc)
            {
                candidates.push_back({ bp.condition, -1, 0 });
            }
        }
        // every register the instruction uses, after the address breakpoints
        for (int reg = 1; reg < CoreDebugRegisterCount && halt.types == 0 && !s_suspended; reg++)
        {
            const int file = reg < CoreDebugRegisterFpr0 ? 0 : 1;
            const int bit = file == 0 ? reg : reg - CoreDebugRegisterFpr0;
            uint32_t types = 0;
            if ((use.read[file] >> bit) & 1)  types |= CoreDebugBreakRead;
            if ((use.write[file] >> bit) & 1) types |= CoreDebugBreakWrite;
            types &= s_registerTypes[reg];
            if (types != 0)
            {
                candidates.push_back({ s_registerConditions[reg], reg, types });
            }
        }
    }

    // outside the lock: a condition reads memory
    t_evaluating = true;
    const auto hit = std::find_if(candidates.begin(), candidates.end(),
        [](const Candidate& c) { return CoreDebugEvaluateCondition(c.condition); });
    t_evaluating = false;
    if (hit == candidates.end())
    {
        return candidates.empty();
    }
    halt.reg = hit->reg;
    halt.regTypes = hit->types;
    return true;
}

// on the emulation thread, before it waits when the run state is paused
void onUpdate(unsigned int pc)
{
    processPending();
    remapWatches();
    if (symbols().getState(M64P_DBG_RUN_STATE) != M64P_DBG_RUNSTATE_PAUSED)
    {
        return;
    }

    CoreDebugHaltListener listener = s_listener;
    CoreDebugHalt halt;
    halt.pc = pc;
    uint32_t flags = 0;
    symbols().triggeredBy(&flags, &halt.accessed);
    if (flags & M64P_BKP_FLAG_READ)  halt.types |= CoreDebugBreakRead;
    if (flags & M64P_BKP_FLAG_WRITE) halt.types |= CoreDebugBreakWrite;

    if (!s_manual && !breakpointWantsHalt(halt) && !s_manual)
    {
        // carry on: the thread isn't waiting yet, so there's no step to post
        symbols().setRunState(M64P_DBG_RUNSTATE_RUNNING);
        return;
    }

    s_halted = true;
    if (s_stopping || listener == nullptr)
    {
        CoreDebugResume();
        return;
    }
    listener(halt);
}

void onVi(void)
{
}

// Whether accessing [physical, physical+4) through the core's memory handlers
// would hit a watchpoint, which outside of a halt would block the caller.
bool wouldTripWatchpoint(uint32_t physical, uint32_t types)
{
    if (!s_active || s_halted || t_evaluating)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    for (const CoreDebugBreakpoint& bp : s_breakpoints)
    {
        uint32_t start = 0;
        if (bp.enabled && (bp.types & types) && CoreDebugTranslateAddress(bp.address, false, start) &&
            physical < start + std::max<uint32_t>(bp.length, 1) && start < physical + 4)
        {
            return true;
        }
    }
    return false;
}

template <typename T>
T* cpuData(m64p_dbg_cpu_data which)
{
    if (!symbols().available || !gameRunning())
    {
        return nullptr;
    }
    return static_cast<T*>(symbols().cpuData(which));
}

} // namespace

CORE_EXPORT void CoreDebugSetRequested(bool requested)
{
    s_requested = requested;
}

CORE_EXPORT bool CoreDebugIsRequested(void)
{
    return s_requested;
}

void CoreDebugOnEmulationStarting(bool allowed)
{
    s_allowed = allowed;
    s_stopping = false;
    s_halted = false;
    s_manual = false;
    s_active = false;
    s_ready = false;
    s_applyPending = false;
    s_tlbWritten = false;
    if (!symbols().available)
    {
        return;
    }

    {
        // the new game's memory map must not inherit the last one's watchpoints
        std::lock_guard<std::mutex> lock(s_breakpointsMutex);
        clearCoreBreakpoints();
        symbols().setFilter(nullptr);
    }
    symbols().setCallbacks(onInit, onUpdate, onVi);

    // stored in the config file, so it's set either way
    m64p_handle section = nullptr;
    if (m64p::Config.OpenSection("Core", &section) == M64ERR_SUCCESS && section != nullptr)
    {
        int enabled = (allowed && s_requested) ? 1 : 0;
        m64p::Config.SetParameter(section, "EnableDebugger", M64TYPE_BOOL, &enabled);
    }
}

void CoreDebugOnFrame(void)
{
    if (!s_stopping)
    {
        s_ready = true;
        if (s_active)
        {
            remapWatches(); // loading a state changes the TLB too
        }
    }
}

void CoreDebugOnEmulationStopping(void)
{
    s_stopping = true;
    s_ready = false;
    s_manual = false;
    if (s_active)
    {
        symbols().setRunState(M64P_DBG_RUNSTATE_RUNNING);
        CoreDebugResume();
    }
}

void CoreDebugOnEmulationStopped(void)
{
    s_active = false;
    s_halted = false;
    s_ready = false;
    s_allowed = true;
}

CORE_EXPORT CoreDebugStatus CoreDebugGetStatus(void)
{
    if (m64p::Core.IsHooked() && !symbols().available)
    {
        return CoreDebugStatus::Unsupported;
    }
    if (!gameRunning())
    {
        return CoreDebugStatus::NotRunning;
    }
    if (!s_allowed)
    {
        return CoreDebugStatus::Netplay;
    }
    if (symbols().getState(M64P_DBG_CPU_DYNACORE) == 2)
    {
        return CoreDebugStatus::Recompiler;
    }
    return s_active ? CoreDebugStatus::Ready : CoreDebugStatus::Detached;
}

CORE_EXPORT bool CoreDebugAttach(void)
{
    if (CoreDebugGetStatus() != CoreDebugStatus::Detached)
    {
        return s_active;
    }
    symbols().setCallbacks(onInit, onUpdate, onVi);
    if (symbols().attach() != M64ERR_SUCCESS)
    {
        return false;
    }
    s_active = true;
    symbols().setFilter(filterInstruction); // which then applies the breakpoints
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    updateBreakpoints();
    return true;
}

CORE_EXPORT void CoreDebugSetHaltListener(CoreDebugHaltListener listener)
{
    s_listener = listener;
}

CORE_EXPORT bool CoreDebugIsHalted(void)
{
    return s_halted;
}

CORE_EXPORT void CoreDebugPause(void)
{
    if (s_active && !s_halted)
    {
        s_manual = true; // filterInstruction() stops at the next instruction
    }
}

CORE_EXPORT void CoreDebugResume(void)
{
    // only post a step when the thread waits for one: the semaphore counts
    if (s_halted.exchange(false))
    {
        s_manual = false;
        symbols().setRunState(M64P_DBG_RUNSTATE_RUNNING);
        symbols().step();
    }
}

CORE_EXPORT void CoreDebugStep(void)
{
    if (s_halted.exchange(false))
    {
        s_manual = true;
        symbols().step();
    }
}

CORE_EXPORT bool CoreDebugAddBreakpoint(const CoreDebugBreakpoint& breakpoint)
{
    // a watchpoint on an unmapped address is kept, and set once its page is mapped
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    auto same = std::find_if(s_breakpoints.begin(), s_breakpoints.end(), [&](const CoreDebugBreakpoint& bp) {
        return bp.address == breakpoint.address && bp.types == breakpoint.types && bp.owner == breakpoint.owner;
    });
    if (same != s_breakpoints.end())
    {
        *same = breakpoint;
    }
    else if (s_breakpoints.size() < kMaxBreakpoints / 2)
    {
        s_breakpoints.push_back(breakpoint);
    }
    else
    {
        return false;
    }
    updateBreakpoints();
    return true;
}

template <typename Predicate>
static void removeBreakpointsIf(Predicate predicate)
{
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    auto end = std::remove_if(s_breakpoints.begin(), s_breakpoints.end(), predicate);
    if (end != s_breakpoints.end())
    {
        s_breakpoints.erase(end, s_breakpoints.end());
        updateBreakpoints();
    }
}

CORE_EXPORT void CoreDebugRemoveBreakpoint(uint32_t address, uint32_t types, CoreDebugBreakOwner owner)
{
    removeBreakpointsIf([&](const CoreDebugBreakpoint& bp) {
        return bp.address == address && bp.types == types && bp.owner == owner;
    });
}

CORE_EXPORT void CoreDebugRemoveBreakpoints(CoreDebugBreakOwner owner)
{
    removeBreakpointsIf([&](const CoreDebugBreakpoint& bp) { return bp.owner == owner; });
}

CORE_EXPORT void CoreDebugSetBreakpointEnabled(uint32_t address, uint32_t types, bool enabled)
{
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    for (CoreDebugBreakpoint& bp : s_breakpoints)
    {
        if (bp.address == address && bp.types == types && bp.owner == CoreDebugBreakOwner::User)
        {
            bp.enabled = enabled;
        }
    }
    updateBreakpoints();
}

CORE_EXPORT std::vector<CoreDebugBreakpoint> CoreDebugGetBreakpoints(void)
{
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    return s_breakpoints;
}

CORE_EXPORT void CoreDebugSetBreakpointsSuspended(bool suspended)
{
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    s_suspended = suspended;
    updateBreakpoints();
}

CORE_EXPORT bool CoreDebugSetRegisterBreakpoint(int reg, uint32_t types)
{
    if (reg <= 0 || reg >= CoreDebugRegisterCount)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    s_registerTypes[reg] = types & (CoreDebugBreakRead | CoreDebugBreakWrite);
    if (s_registerTypes[reg] == 0)
    {
        s_registerConditions[reg].clear();
    }
    updateBreakpoints();
    return !m64p::Core.IsHooked() || symbols().available;
}

CORE_EXPORT uint32_t CoreDebugGetRegisterBreakpoint(int reg)
{
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    return (reg >= 0 && reg < CoreDebugRegisterCount) ? s_registerTypes[reg] : 0;
}

CORE_EXPORT void CoreDebugSetRegisterCondition(int reg, const std::string& condition)
{
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    if (reg > 0 && reg < CoreDebugRegisterCount)
    {
        s_registerConditions[reg] = condition;
    }
}

CORE_EXPORT std::string CoreDebugGetRegisterCondition(int reg)
{
    std::lock_guard<std::mutex> lock(s_breakpointsMutex);
    return (reg >= 0 && reg < CoreDebugRegisterCount) ? s_registerConditions[reg] : std::string();
}

CORE_EXPORT bool CoreDebugTranslateAddress(uint32_t address, bool write, uint32_t& physical)
{
    if ((address & 0xC0000000) == 0x80000000) // KSEG0 and KSEG1
    {
        physical = address & 0x1FFFFFFF;
        return true;
    }

    const TlbEntry* entries = cpuData<TlbEntry>(M64P_CPU_TLB);
    if (entries == nullptr)
    {
        return false;
    }
    for (int i = 0; i < 32; i++)
    {
        const TlbEntry& e = entries[i];
        if (e.v_even && (!write || e.d_even) && address >= e.start_even && address <= e.end_even)
        {
            physical = e.phys_even + (address - e.start_even);
            return physical < 0x20000000;
        }
        if (e.v_odd && (!write || e.d_odd) && address >= e.start_odd && address <= e.end_odd)
        {
            physical = e.phys_odd + (address - e.start_odd);
            return physical < 0x20000000;
        }
    }
    return false;
}

static bool isSpMemory(uint32_t physical) { return physical >= 0x04000000 && physical < 0x04002000; }
static bool isCartRom(uint32_t physical)  { return physical >= 0x10000000 && physical < 0x1FC00000; }

// RDRAM, the RSP's memory and the cartridge ROM. Other hardware registers
// aren't read: reading them can change the machine.
CORE_EXPORT bool CoreDebugReadWord(uint32_t address, uint32_t& value)
{
    uint32_t physical = 0;
    if (!symbols().available || !gameRunning() || (address & 3) != 0 ||
        !CoreDebugTranslateAddress(address, false, physical))
    {
        return false;
    }
    if (physical < kRdramSize)
    {
        const uint32_t* rdram = static_cast<const uint32_t*>(symbols().memGetPointer(M64P_DBG_PTR_RDRAM));
        value = rdram[physical >> 2];
        return true;
    }
    if ((isSpMemory(physical) || isCartRom(physical)) && !wouldTripWatchpoint(physical, CoreDebugBreakRead))
    {
        value = symbols().read32(0xA0000000 | physical);
        return true;
    }
    return false;
}

CORE_EXPORT bool CoreDebugReadByte(uint32_t address, uint8_t& value)
{
    uint32_t word = 0;
    if (!CoreDebugReadWord(address & ~3u, word))
    {
        return false;
    }
    value = static_cast<uint8_t>(word >> ((3 - (address & 3)) * 8));
    return true;
}

// never in netplay or a replay, and not under the recompiler, whose blocks
// can't safely be dropped from outside
static bool canWrite(void)
{
    return symbols().available && gameRunning() && s_allowed && s_active &&
           symbols().getState(M64P_DBG_CPU_DYNACORE) != 2;
}

// on the emulation thread, or while it doesn't run
static bool writeWord(uint32_t address, uint32_t value)
{
    uint32_t physical = 0;
    if (!CoreDebugTranslateAddress(address, false, physical) ||
        (physical >= kRdramSize && !isSpMemory(physical)) ||
        wouldTripWatchpoint(physical, CoreDebugBreakWrite))
    {
        return false;
    }
    // through the core, so that it drops the code it has decoded there
    uint32_t writable = 0;
    const bool mapped = (address & 0xC0000000) != 0x80000000 &&
                        CoreDebugTranslateAddress(address, true, writable);
    symbols().write32(mapped ? address : (0x80000000 | physical), value);
    return true;
}

CORE_EXPORT bool CoreDebugWriteWord(uint32_t address, uint32_t value)
{
    if (!canWrite() || (address & 3) != 0)
    {
        return false;
    }
    return runOnEmulationThread([=] { return writeWord(address, value); });
}

CORE_EXPORT bool CoreDebugWriteByte(uint32_t address, uint8_t value)
{
    if (!canWrite())
    {
        return false;
    }
    return runOnEmulationThread([=] {
        uint32_t word = 0;
        if (!CoreDebugReadWord(address & ~3u, word))
        {
            return false;
        }
        const int shift = (3 - (address & 3)) * 8;
        word = (word & ~(0xFFu << shift)) | (static_cast<uint32_t>(value) << shift);
        return writeWord(address & ~3u, word);
    });
}

CORE_EXPORT bool CoreDebugIsPureInterpreter(void)
{
    return symbols().available && gameRunning() && symbols().getState(M64P_DBG_CPU_DYNACORE) == 0;
}

CORE_EXPORT bool CoreDebugGetRegisters(CoreDebugRegisters& registers)
{
    const uint32_t* pc  = cpuData<uint32_t>(M64P_CPU_PC);
    const uint64_t* gpr = cpuData<uint64_t>(M64P_CPU_REG_REG);
    const uint64_t* hi  = cpuData<uint64_t>(M64P_CPU_REG_HI);
    const uint64_t* lo  = cpuData<uint64_t>(M64P_CPU_REG_LO);
    const uint32_t* cp0 = cpuData<uint32_t>(M64P_CPU_REG_COP0);
    uint32_t* const* fpr = cpuData<uint32_t*>(M64P_CPU_REG_COP1_SIMPLE_PTR);
    if (!pc || !gpr || !hi || !lo || !cp0 || !fpr || !fpr[0])
    {
        return false;
    }
    registers.pc = *pc;
    std::memcpy(registers.gpr, gpr, sizeof(registers.gpr));
    registers.hi = *hi;
    registers.lo = *lo;
    registers.badVAddr = cp0[8];
    registers.status = cp0[12];
    registers.cause = cp0[13];
    for (int i = 0; i < 32; i++)
    {
        registers.fpr[i] = *fpr[i];
    }
    return true;
}

CORE_EXPORT bool CoreDebugSetGPR(int index, uint64_t value)
{
    uint64_t* gpr = cpuData<uint64_t>(M64P_CPU_REG_REG);
    if (!s_halted || gpr == nullptr || index <= 0 || index >= 32)
    {
        return false;
    }
    gpr[index] = value;
    return true;
}

CORE_EXPORT bool CoreDebugSetHiLo(bool hi, uint64_t value)
{
    uint64_t* reg = cpuData<uint64_t>(hi ? M64P_CPU_REG_HI : M64P_CPU_REG_LO);
    if (!s_halted || reg == nullptr)
    {
        return false;
    }
    *reg = value;
    return true;
}

CORE_EXPORT bool CoreDebugSetFPR(int index, uint32_t bits)
{
    uint32_t* const* fpr = cpuData<uint32_t*>(M64P_CPU_REG_COP1_SIMPLE_PTR);
    if (!s_halted || fpr == nullptr || index < 0 || index >= 32)
    {
        return false;
    }
    *fpr[index] = bits;
    return true;
}
