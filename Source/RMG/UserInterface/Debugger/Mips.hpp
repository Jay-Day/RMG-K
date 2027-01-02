/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#ifndef DEBUGGER_MIPS_HPP
#define DEBUGGER_MIPS_HPP

#include <QString>

#include <RMG-Core/Debugger.hpp>

// What the debugger needs to know about the R4300's instructions.
namespace Debugger::Mips
{

extern const char* const RegisterNames[32];

struct Flow
{
    enum Kind { None, Branch, Jump, Call, IndirectJump, IndirectCall, Return };
    Kind kind = None;
    bool conditional = false;
    bool hasTarget = false; // known from the instruction alone
    uint32_t target = 0;
};

Flow analyze(uint32_t instruction, uint32_t address);
bool isCall(const Flow& flow);
// Whether a conditional branch would be taken with these registers.
bool isTaken(uint32_t instruction, const CoreDebugRegisters& registers, uint32_t fcr31);
// The address a load or store accesses with these registers.
bool memoryOperand(uint32_t instruction, const CoreDebugRegisters& registers, uint32_t& address, bool& isStore);

// Words that aren't instructions come out as ".word".
QString disassemble(uint32_t instruction, uint32_t address);
// Assembles one instruction. Branch and jump targets are absolute addresses.
bool assemble(const QString& text, uint32_t address, uint32_t& instruction, QString& error);

// The registers an instruction reads or writes, as bits by register number.
struct Usage
{
    uint32_t gpr = 0;
    uint32_t fpr = 0;
    bool hi = false;
    bool lo = false;
};
Usage usage(uint32_t instruction);

} // namespace Debugger::Mips

#endif // DEBUGGER_MIPS_HPP
