/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 * Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_DEBUGGER_HPP
#define CORE_DEBUGGER_HPP

#include "Library.hpp"

#include <cstdint>
#include <string>
#include <vector>

// The debugger's view of the emulated machine. Everything here is called from
// the UI thread; only the halt listener runs on the emulation thread.
//
// Memory access never goes through a path that can raise an exception in the
// emulated CPU: unmapped addresses just fail.

enum class CoreDebugStatus
{
    Unsupported, // the core was built without debugger support
    NotRunning,
    Netplay,     // never debugged
    Recompiler,  // the game has to be restarted to run in an interpreter
    Detached,    // running, CoreDebugAttach() will switch the debugger on
    Ready,
};

// breakpoint types, combinable
constexpr uint32_t CoreDebugBreakExec  = 0x1;
constexpr uint32_t CoreDebugBreakRead  = 0x2;
constexpr uint32_t CoreDebugBreakWrite = 0x4;

enum class CoreDebugBreakOwner
{
    User,
    Temporary, // step over
    Gdb,
};

struct CoreDebugBreakpoint
{
    uint32_t address = 0;
    uint32_t length  = 4;
    uint32_t types   = CoreDebugBreakExec;
    bool enabled     = true;
    CoreDebugBreakOwner owner = CoreDebugBreakOwner::User;
    std::string condition; // halts only when true (DebuggerCondition.hpp)
};

struct CoreDebugHalt
{
    uint32_t pc       = 0;
    uint32_t types    = 0; // CoreDebugBreakRead/Write for a watchpoint hit
    uint32_t accessed = 0; // the watched physical address
    int      reg      = -1; // the register whose breakpoint was hit
    uint32_t regTypes = 0;  // and whether it was about to be read or written
};

struct CoreDebugRegisters
{
    uint32_t pc = 0;
    uint64_t gpr[32] = {};
    uint64_t hi = 0, lo = 0;
    uint32_t status = 0, cause = 0, badVAddr = 0;
    uint32_t fpr[32] = {}; // single precision bits
};

// register numbers for breakpoints: 0 to 31 are the CPU's
constexpr int CoreDebugRegisterHi    = 32;
constexpr int CoreDebugRegisterLo    = 33;
constexpr int CoreDebugRegisterFpr0  = 34;
constexpr int CoreDebugRegisterCount = 66;

typedef void (*CoreDebugHaltListener)(const CoreDebugHalt& halt);

// Whether the user is using the debugger (window open, or GDB listening).
CORE_EXPORT void CoreDebugSetRequested(bool requested);
CORE_EXPORT bool CoreDebugIsRequested(void);

// Emulation lifecycle
void CoreDebugOnEmulationStarting(bool allowed);
void CoreDebugOnFrame(void); // the machine exists and can be looked at
void CoreDebugOnEmulationStopping(void);
void CoreDebugOnEmulationStopped(void);

CORE_EXPORT CoreDebugStatus CoreDebugGetStatus(void);
CORE_EXPORT bool CoreDebugAttach(void);
// the pure interpreter doesn't halt in delay slots
CORE_EXPORT bool CoreDebugIsPureInterpreter(void);

// Run control. The listener is called when the game halts.
CORE_EXPORT void CoreDebugSetHaltListener(CoreDebugHaltListener listener);
CORE_EXPORT bool CoreDebugIsHalted(void);
CORE_EXPORT void CoreDebugPause(void);
CORE_EXPORT void CoreDebugResume(void);
CORE_EXPORT void CoreDebugStep(void);

// Breakpoints and watchpoints
CORE_EXPORT bool CoreDebugAddBreakpoint(const CoreDebugBreakpoint& breakpoint);
CORE_EXPORT void CoreDebugRemoveBreakpoint(uint32_t address, uint32_t types, CoreDebugBreakOwner owner);
CORE_EXPORT void CoreDebugRemoveBreakpoints(CoreDebugBreakOwner owner);
CORE_EXPORT void CoreDebugSetBreakpointEnabled(uint32_t address, uint32_t types, bool enabled);
CORE_EXPORT std::vector<CoreDebugBreakpoint> CoreDebugGetBreakpoints(void);
// Halts before an instruction that reads or writes a register. types is
// CoreDebugBreakRead and/or CoreDebugBreakWrite, 0 to remove.
CORE_EXPORT bool CoreDebugSetRegisterBreakpoint(int reg, uint32_t types);
CORE_EXPORT uint32_t CoreDebugGetRegisterBreakpoint(int reg);
CORE_EXPORT void CoreDebugSetRegisterCondition(int reg, const std::string& condition);
CORE_EXPORT std::string CoreDebugGetRegisterCondition(int reg);
// Keeps the user's breakpoints but stops them from halting the game.
CORE_EXPORT void CoreDebugSetBreakpointsSuspended(bool suspended);

// Machine state
CORE_EXPORT bool CoreDebugTranslateAddress(uint32_t address, bool write, uint32_t& physical);
CORE_EXPORT bool CoreDebugReadWord(uint32_t address, uint32_t& value);
CORE_EXPORT bool CoreDebugWriteWord(uint32_t address, uint32_t value);
CORE_EXPORT bool CoreDebugReadByte(uint32_t address, uint8_t& value);
CORE_EXPORT bool CoreDebugWriteByte(uint32_t address, uint8_t value);
CORE_EXPORT bool CoreDebugGetRegisters(CoreDebugRegisters& registers);
CORE_EXPORT bool CoreDebugSetGPR(int index, uint64_t value);
CORE_EXPORT bool CoreDebugSetHiLo(bool hi, uint64_t value);
CORE_EXPORT bool CoreDebugSetFPR(int index, uint32_t bits);

#endif // CORE_DEBUGGER_HPP
