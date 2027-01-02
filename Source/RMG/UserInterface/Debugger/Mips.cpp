/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#include "Mips.hpp"

#include <QStringList>

#include <cstring>

namespace Debugger::Mips
{

const char* const RegisterNames[32] = {
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
    "t0",   "t1", "t2", "t3", "t4", "t5", "t6", "t7",
    "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7",
    "t8",   "t9", "k0", "k1", "gp", "sp", "s8", "ra"
};

static const char* const Cop0Names[32] = {
    "index",    "random",   "entrylo0", "entrylo1", "context",  "pagemask", "wired",    "cop0r7",
    "badvaddr", "count",    "entryhi",  "compare",  "status",   "cause",    "epc",      "prid",
    "config",   "lladdr",   "watchlo",  "watchhi",  "xcontext", "cop0r21",  "cop0r22",  "cop0r23",
    "cop0r24",  "cop0r25",  "parity",   "cacheerr", "taglo",    "taghi",    "errorepc", "cop0r31"
};

// One table for both directions, so that what's shown can be typed back.
// Operands: d s t registers, a shift amount, i signed and u unsigned immediate,
// o offset(base), p branch target, j jump target, D S T FPU registers,
// c COP0 register, C FPU control register, k cache operation, x code.
struct Entry
{
    const char* name;
    uint32_t match;
    uint32_t mask;
    const char* operands;
};

#define SPECIAL(f)      (static_cast<uint32_t>(f))
#define REGIMM(r)       (0x04000000u | (static_cast<uint32_t>(r) << 16))
#define OP(o)           (static_cast<uint32_t>(o) << 26)
#define COP(z, rs)      (OP(0x10 + (z)) | (static_cast<uint32_t>(rs) << 21))
#define FPU(fmt, f)     (COP(1, fmt) | static_cast<uint32_t>(f))
#define FPU3(n, f)      { n ".s", FPU(16, f), 0xFFE0003F, "DST" }, { n ".d", FPU(17, f), 0xFFE0003F, "DST" }
#define FPU2(n, f)      { n ".s", FPU(16, f), 0xFFFF003F, "DS" },  { n ".d", FPU(17, f), 0xFFFF003F, "DS" }
#define FCMP(n, f)      { "c." n ".s", FPU(16, f), 0xFFE007FF, "ST" }, { "c." n ".d", FPU(17, f), 0xFFE007FF, "ST" }

static const Entry Table[] = {
    { "sll", SPECIAL(0x00), 0xFFE0003F, "dta" }, { "srl", SPECIAL(0x02), 0xFFE0003F, "dta" },
    { "sra", SPECIAL(0x03), 0xFFE0003F, "dta" }, { "sllv", SPECIAL(0x04), 0xFC0007FF, "dts" },
    { "srlv", SPECIAL(0x06), 0xFC0007FF, "dts" }, { "srav", SPECIAL(0x07), 0xFC0007FF, "dts" },
    { "jr", SPECIAL(0x08), 0xFC1FFFFF, "s" }, { "jalr", SPECIAL(0x09), 0xFC1F07FF, "ds" },
    { "syscall", SPECIAL(0x0C), 0xFC00003F, "x" }, { "break", SPECIAL(0x0D), 0xFC00003F, "x" },
    { "sync", SPECIAL(0x0F), 0xFFFFFFFF, "" },
    { "mfhi", SPECIAL(0x10), 0xFFFF07FF, "d" }, { "mthi", SPECIAL(0x11), 0xFC1FFFFF, "s" },
    { "mflo", SPECIAL(0x12), 0xFFFF07FF, "d" }, { "mtlo", SPECIAL(0x13), 0xFC1FFFFF, "s" },
    { "dsllv", SPECIAL(0x14), 0xFC0007FF, "dts" }, { "dsrlv", SPECIAL(0x16), 0xFC0007FF, "dts" },
    { "dsrav", SPECIAL(0x17), 0xFC0007FF, "dts" },
    { "mult", SPECIAL(0x18), 0xFC00FFFF, "st" }, { "multu", SPECIAL(0x19), 0xFC00FFFF, "st" },
    { "div", SPECIAL(0x1A), 0xFC00FFFF, "st" }, { "divu", SPECIAL(0x1B), 0xFC00FFFF, "st" },
    { "dmult", SPECIAL(0x1C), 0xFC00FFFF, "st" }, { "dmultu", SPECIAL(0x1D), 0xFC00FFFF, "st" },
    { "ddiv", SPECIAL(0x1E), 0xFC00FFFF, "st" }, { "ddivu", SPECIAL(0x1F), 0xFC00FFFF, "st" },
    { "add", SPECIAL(0x20), 0xFC0007FF, "dst" }, { "addu", SPECIAL(0x21), 0xFC0007FF, "dst" },
    { "sub", SPECIAL(0x22), 0xFC0007FF, "dst" }, { "subu", SPECIAL(0x23), 0xFC0007FF, "dst" },
    { "and", SPECIAL(0x24), 0xFC0007FF, "dst" }, { "or", SPECIAL(0x25), 0xFC0007FF, "dst" },
    { "xor", SPECIAL(0x26), 0xFC0007FF, "dst" }, { "nor", SPECIAL(0x27), 0xFC0007FF, "dst" },
    { "slt", SPECIAL(0x2A), 0xFC0007FF, "dst" }, { "sltu", SPECIAL(0x2B), 0xFC0007FF, "dst" },
    { "dadd", SPECIAL(0x2C), 0xFC0007FF, "dst" }, { "daddu", SPECIAL(0x2D), 0xFC0007FF, "dst" },
    { "dsub", SPECIAL(0x2E), 0xFC0007FF, "dst" }, { "dsubu", SPECIAL(0x2F), 0xFC0007FF, "dst" },
    { "tge", SPECIAL(0x30), 0xFC00003F, "stx" }, { "tgeu", SPECIAL(0x31), 0xFC00003F, "stx" },
    { "tlt", SPECIAL(0x32), 0xFC00003F, "stx" }, { "tltu", SPECIAL(0x33), 0xFC00003F, "stx" },
    { "teq", SPECIAL(0x34), 0xFC00003F, "stx" }, { "tne", SPECIAL(0x36), 0xFC00003F, "stx" },
    { "dsll", SPECIAL(0x38), 0xFFE0003F, "dta" }, { "dsrl", SPECIAL(0x3A), 0xFFE0003F, "dta" },
    { "dsra", SPECIAL(0x3B), 0xFFE0003F, "dta" }, { "dsll32", SPECIAL(0x3C), 0xFFE0003F, "dta" },
    { "dsrl32", SPECIAL(0x3E), 0xFFE0003F, "dta" }, { "dsra32", SPECIAL(0x3F), 0xFFE0003F, "dta" },

    { "bltz", REGIMM(0x00), 0xFC1F0000, "sp" }, { "bgez", REGIMM(0x01), 0xFC1F0000, "sp" },
    { "bltzl", REGIMM(0x02), 0xFC1F0000, "sp" }, { "bgezl", REGIMM(0x03), 0xFC1F0000, "sp" },
    { "tgei", REGIMM(0x08), 0xFC1F0000, "si" }, { "tgeiu", REGIMM(0x09), 0xFC1F0000, "si" },
    { "tlti", REGIMM(0x0A), 0xFC1F0000, "si" }, { "tltiu", REGIMM(0x0B), 0xFC1F0000, "si" },
    { "teqi", REGIMM(0x0C), 0xFC1F0000, "si" }, { "tnei", REGIMM(0x0E), 0xFC1F0000, "si" },
    { "bltzal", REGIMM(0x10), 0xFC1F0000, "sp" }, { "bgezal", REGIMM(0x11), 0xFC1F0000, "sp" },
    { "bltzall", REGIMM(0x12), 0xFC1F0000, "sp" }, { "bgezall", REGIMM(0x13), 0xFC1F0000, "sp" },

    { "j", OP(0x02), 0xFC000000, "j" }, { "jal", OP(0x03), 0xFC000000, "j" },
    { "beq", OP(0x04), 0xFC000000, "stp" }, { "bne", OP(0x05), 0xFC000000, "stp" },
    { "blez", OP(0x06), 0xFC1F0000, "sp" }, { "bgtz", OP(0x07), 0xFC1F0000, "sp" },
    { "addi", OP(0x08), 0xFC000000, "tsi" }, { "addiu", OP(0x09), 0xFC000000, "tsi" },
    { "slti", OP(0x0A), 0xFC000000, "tsi" }, { "sltiu", OP(0x0B), 0xFC000000, "tsi" },
    { "andi", OP(0x0C), 0xFC000000, "tsu" }, { "ori", OP(0x0D), 0xFC000000, "tsu" },
    { "xori", OP(0x0E), 0xFC000000, "tsu" }, { "lui", OP(0x0F), 0xFFE00000, "tu" },
    { "beql", OP(0x14), 0xFC000000, "stp" }, { "bnel", OP(0x15), 0xFC000000, "stp" },
    { "blezl", OP(0x16), 0xFC1F0000, "sp" }, { "bgtzl", OP(0x17), 0xFC1F0000, "sp" },
    { "daddi", OP(0x18), 0xFC000000, "tsi" }, { "daddiu", OP(0x19), 0xFC000000, "tsi" },
    { "ldl", OP(0x1A), 0xFC000000, "to" }, { "ldr", OP(0x1B), 0xFC000000, "to" },
    { "lb", OP(0x20), 0xFC000000, "to" }, { "lh", OP(0x21), 0xFC000000, "to" },
    { "lwl", OP(0x22), 0xFC000000, "to" }, { "lw", OP(0x23), 0xFC000000, "to" },
    { "lbu", OP(0x24), 0xFC000000, "to" }, { "lhu", OP(0x25), 0xFC000000, "to" },
    { "lwr", OP(0x26), 0xFC000000, "to" }, { "lwu", OP(0x27), 0xFC000000, "to" },
    { "sb", OP(0x28), 0xFC000000, "to" }, { "sh", OP(0x29), 0xFC000000, "to" },
    { "swl", OP(0x2A), 0xFC000000, "to" }, { "sw", OP(0x2B), 0xFC000000, "to" },
    { "sdl", OP(0x2C), 0xFC000000, "to" }, { "sdr", OP(0x2D), 0xFC000000, "to" },
    { "swr", OP(0x2E), 0xFC000000, "to" }, { "cache", OP(0x2F), 0xFC000000, "ko" },
    { "ll", OP(0x30), 0xFC000000, "to" }, { "lwc1", OP(0x31), 0xFC000000, "To" },
    { "lld", OP(0x34), 0xFC000000, "to" }, { "ldc1", OP(0x35), 0xFC000000, "To" },
    { "ld", OP(0x37), 0xFC000000, "to" }, { "sc", OP(0x38), 0xFC000000, "to" },
    { "swc1", OP(0x39), 0xFC000000, "To" }, { "scd", OP(0x3C), 0xFC000000, "to" },
    { "sdc1", OP(0x3D), 0xFC000000, "To" }, { "sd", OP(0x3F), 0xFC000000, "to" },

    { "mfc0", COP(0, 0), 0xFFE007FF, "tc" }, { "dmfc0", COP(0, 1), 0xFFE007FF, "tc" },
    { "mtc0", COP(0, 4), 0xFFE007FF, "tc" }, { "dmtc0", COP(0, 5), 0xFFE007FF, "tc" },
    { "tlbr", 0x42000001, 0xFFFFFFFF, "" }, { "tlbwi", 0x42000002, 0xFFFFFFFF, "" },
    { "tlbwr", 0x42000006, 0xFFFFFFFF, "" }, { "tlbp", 0x42000008, 0xFFFFFFFF, "" },
    { "eret", 0x42000018, 0xFFFFFFFF, "" },

    { "mfc1", COP(1, 0), 0xFFE007FF, "tS" }, { "dmfc1", COP(1, 1), 0xFFE007FF, "tS" },
    { "cfc1", COP(1, 2), 0xFFE007FF, "tC" }, { "mtc1", COP(1, 4), 0xFFE007FF, "tS" },
    { "dmtc1", COP(1, 5), 0xFFE007FF, "tS" }, { "ctc1", COP(1, 6), 0xFFE007FF, "tC" },
    { "bc1f", 0x45000000, 0xFFFF0000, "p" }, { "bc1t", 0x45010000, 0xFFFF0000, "p" },
    { "bc1fl", 0x45020000, 0xFFFF0000, "p" }, { "bc1tl", 0x45030000, 0xFFFF0000, "p" },

    FPU3("add", 0), FPU3("sub", 1), FPU3("mul", 2), FPU3("div", 3),
    FPU2("sqrt", 4), FPU2("abs", 5), FPU2("mov", 6), FPU2("neg", 7),
    FPU2("round.l", 8), FPU2("trunc.l", 9), FPU2("ceil.l", 10), FPU2("floor.l", 11),
    FPU2("round.w", 12), FPU2("trunc.w", 13), FPU2("ceil.w", 14), FPU2("floor.w", 15),
    { "cvt.s.d", FPU(17, 32), 0xFFFF003F, "DS" }, { "cvt.s.w", FPU(20, 32), 0xFFFF003F, "DS" },
    { "cvt.s.l", FPU(21, 32), 0xFFFF003F, "DS" }, { "cvt.d.s", FPU(16, 33), 0xFFFF003F, "DS" },
    { "cvt.d.w", FPU(20, 33), 0xFFFF003F, "DS" }, { "cvt.d.l", FPU(21, 33), 0xFFFF003F, "DS" },
    { "cvt.w.s", FPU(16, 36), 0xFFFF003F, "DS" }, { "cvt.w.d", FPU(17, 36), 0xFFFF003F, "DS" },
    { "cvt.l.s", FPU(16, 37), 0xFFFF003F, "DS" }, { "cvt.l.d", FPU(17, 37), 0xFFFF003F, "DS" },
    FCMP("f", 48), FCMP("un", 49), FCMP("eq", 50), FCMP("ueq", 51), FCMP("olt", 52), FCMP("ult", 53),
    FCMP("ole", 54), FCMP("ule", 55), FCMP("sf", 56), FCMP("ngle", 57), FCMP("seq", 58), FCMP("ngl", 59),
    FCMP("lt", 60), FCMP("nge", 61), FCMP("le", 62), FCMP("ngt", 63),
};

static uint32_t opcode(uint32_t i) { return i >> 26; }
static uint32_t rs(uint32_t i)     { return (i >> 21) & 31; }
static uint32_t rt(uint32_t i)     { return (i >> 16) & 31; }
static int32_t  imm(uint32_t i)    { return static_cast<int16_t>(i & 0xFFFF); }

static uint32_t branchTarget(uint32_t i, uint32_t address)
{
    return address + 4 + (static_cast<uint32_t>(imm(i)) << 2);
}

static uint32_t jumpTarget(uint32_t i, uint32_t address)
{
    return ((address + 4) & 0xF0000000) | ((i & 0x03FFFFFF) << 2);
}

Flow analyze(uint32_t i, uint32_t address)
{
    Flow flow;
    auto branch = [&](Flow::Kind kind, bool conditional) {
        flow.kind = kind;
        flow.conditional = conditional;
        flow.hasTarget = true;
        flow.target = branchTarget(i, address);
    };

    switch (opcode(i))
    {
    case 0x00: // SPECIAL
        if ((i & 63) == 0x08) // jr
            flow.kind = rs(i) == 31 ? Flow::Return : Flow::IndirectJump;
        else if ((i & 63) == 0x09) // jalr
            flow.kind = Flow::IndirectCall;
        break;
    case 0x01: // REGIMM: bltz, bgez, their likely and linking forms
        if (rt(i) <= 0x03 || (rt(i) >= 0x10 && rt(i) <= 0x13))
        {
            const bool always = rs(i) == 0 && (rt(i) & 1); // bal
            branch(rt(i) >= 0x10 ? Flow::Call : Flow::Branch, !always);
        }
        break;
    case 0x02: // j
    case 0x03: // jal
        flow.kind = opcode(i) == 0x02 ? Flow::Jump : Flow::Call;
        flow.hasTarget = true;
        flow.target = jumpTarget(i, address);
        break;
    case 0x04: case 0x14: // beq(l)
        branch(Flow::Branch, !(rs(i) == rt(i)));
        break;
    case 0x05: case 0x15: // bne(l)
    case 0x06: case 0x16: // blez(l)
    case 0x07: case 0x17: // bgtz(l)
        branch(Flow::Branch, true);
        break;
    case 0x11: // bc1f, bc1t
        if (rs(i) == 0x08)
            branch(Flow::Branch, true);
        break;
    default:
        break;
    }
    return flow;
}

bool isCall(const Flow& flow)
{
    return flow.kind == Flow::Call || flow.kind == Flow::IndirectCall;
}

bool isTaken(uint32_t i, const CoreDebugRegisters& regs, uint32_t fcr31)
{
    const int64_t a = static_cast<int64_t>(regs.gpr[rs(i)]);
    const int64_t b = static_cast<int64_t>(regs.gpr[rt(i)]);
    switch (opcode(i))
    {
    case 0x01: return (rt(i) & 1) ? a >= 0 : a < 0;
    case 0x04: case 0x14: return a == b;
    case 0x05: case 0x15: return a != b;
    case 0x06: case 0x16: return a <= 0;
    case 0x07: case 0x17: return a > 0;
    case 0x11: return ((fcr31 >> 23) & 1) == (rt(i) & 1);
    default: return true;
    }
}

bool memoryOperand(uint32_t i, const CoreDebugRegisters& regs, uint32_t& address, bool& isStore)
{
    const uint32_t op = opcode(i);
    const bool load = (op >= 0x20 && op <= 0x27) || op == 0x1A || op == 0x1B ||
                      op == 0x30 || op == 0x31 || op == 0x34 || op == 0x35 || op == 0x37;
    const bool store = (op >= 0x28 && op <= 0x2E) || op == 0x38 || op == 0x39 ||
                       op == 0x3C || op == 0x3D || op == 0x3F;
    if (!load && !store)
        return false;
    address = static_cast<uint32_t>(regs.gpr[rs(i)]) + static_cast<uint32_t>(imm(i));
    isStore = store;
    return true;
}

// small numbers in decimal, the rest in hexadecimal
static QString number(int64_t value)
{
    const QString sign = value < 0 ? QStringLiteral("-") : QString();
    const uint64_t magnitude = static_cast<uint64_t>(value < 0 ? -value : value);
    return magnitude < 10 ? sign + QString::number(magnitude) : sign + "0x" + QString::number(magnitude, 16);
}

static QString address32(uint32_t value)
{
    return "0x" + QString::number(value, 16).rightJustified(8, '0').toUpper();
}

static QString operand(char kind, uint32_t i, uint32_t address)
{
    const uint32_t rd = (i >> 11) & 31, sa = (i >> 6) & 31;
    switch (kind)
    {
    case 'd': return RegisterNames[rd];
    case 's': return RegisterNames[rs(i)];
    case 't': return RegisterNames[rt(i)];
    case 'a': return QString::number(sa);
    case 'i': return number(imm(i));
    case 'u': return number(i & 0xFFFF);
    case 'o': return number(imm(i)) + "(" + RegisterNames[rs(i)] + ")";
    case 'p': return address32(branchTarget(i, address));
    case 'j': return address32(jumpTarget(i, address));
    case 'D': return "f" + QString::number(sa);
    case 'S': return "f" + QString::number(rd);
    case 'T': return "f" + QString::number(rt(i));
    case 'c': return Cop0Names[rd];
    case 'C': return "f" + QString::number(rd);
    case 'k': return number(rt(i));
    default:  return {};
    }
}

// syscall and break have a 20-bit code, the traps a 10-bit one above the funct
static uint32_t codeMask(const Entry& e)
{
    return e.operands[0] == 'x' ? 0xFFFFF : 0x3FF;
}

QString disassemble(uint32_t i, uint32_t address)
{
    if (i == 0)
        return QStringLiteral("nop");

    // the common shorthands
    if ((i & 0xFFFF0000) == OP(0x04))
        return "b " + operand('p', i, address);
    if (opcode(i) == 0x04 && rt(i) == 0)
        return "beqz " + operand('s', i, address) + ", " + operand('p', i, address);
    if (opcode(i) == 0x05 && rt(i) == 0)
        return "bnez " + operand('s', i, address) + ", " + operand('p', i, address);
    if (opcode(i) == 0x09 && rs(i) == 0)
        return "li " + operand('t', i, address) + ", " + operand('i', i, address);
    if ((i & 0xFC1F07FF) == SPECIAL(0x25))
        return "move " + operand('d', i, address) + ", " + operand('s', i, address);

    for (const Entry& e : Table)
    {
        if ((i & e.mask) != e.match)
            continue;
        QStringList operands;
        for (const char* k = e.operands; *k != '\0'; k++)
        {
            // jalr's destination is ra unless said otherwise
            if (std::strcmp(e.name, "jalr") == 0 && *k == 'd' && ((i >> 11) & 31) == 31)
                continue;
            if (*k == 'x') // no code, no operand
            {
                const uint32_t code = (i >> 6) & codeMask(e);
                if (code != 0)
                    operands << number(code);
                continue;
            }
            operands << operand(*k, i, address);
        }
        const QString name = QString::fromLatin1(e.name);
        return operands.isEmpty() ? name : name + " " + operands.join(", ");
    }
    return ".word " + address32(i);
}

Usage usage(uint32_t i)
{
    Usage used;
    if (i == 0)
        return used;
    for (const Entry& e : Table)
    {
        if ((i & e.mask) != e.match)
            continue;
        for (const char* k = e.operands; *k != '\0'; k++)
        {
            switch (*k)
            {
            case 'd': used.gpr |= 1u << ((i >> 11) & 31); break;
            case 's': case 'o': used.gpr |= 1u << rs(i); break;
            case 't': used.gpr |= 1u << rt(i); break;
            case 'D': used.fpr |= 1u << ((i >> 6) & 31); break;
            case 'S': used.fpr |= 1u << ((i >> 11) & 31); break;
            case 'T': used.fpr |= 1u << rt(i); break;
            default: break;
            }
        }
        // and the ones it doesn't name
        const QLatin1String name(e.name);
        if (name == QLatin1String("jal") || name == QLatin1String("bltzal") || name == QLatin1String("bgezal") ||
            name == QLatin1String("bltzall") || name == QLatin1String("bgezall"))
            used.gpr |= 1u << 31;
        const bool wide = opcode(i) == 0 && (i & 63) >= 0x18 && (i & 63) <= 0x1F; // mult, div
        used.hi = wide || name == QLatin1String("mfhi") || name == QLatin1String("mthi");
        used.lo = wide || name == QLatin1String("mflo") || name == QLatin1String("mtlo");
        break;
    }
    used.gpr &= ~1u; // zero is never anything else
    return used;
}

static int registerNumber(QString name)
{
    name.remove(QLatin1Char('$'));
    if (name == "fp") return 30;
    for (int i = 0; i < 32; i++)
        if (name == RegisterNames[i])
            return i;
    bool ok = false;
    const int n = (name.startsWith('r') ? name.mid(1) : name).toInt(&ok);
    return ok && n >= 0 && n < 32 ? n : -1;
}

// "f12" or "12"
static int fpuNumber(QString name)
{
    name.remove(QLatin1Char('$'));
    if (name.startsWith('f'))
        name.remove(0, 1);
    bool ok = false;
    const int n = name.toInt(&ok);
    return ok && n >= 0 && n < 32 ? n : -1;
}

// decimal, or hexadecimal with 0x
static bool parseNumber(QString text, int64_t& value)
{
    text = text.trimmed();
    const bool negative = text.startsWith('-');
    if (negative) text.remove(0, 1);
    bool ok = false;
    const qulonglong magnitude = text.startsWith("0x") ? text.mid(2).toULongLong(&ok, 16) : text.toULongLong(&ok, 10);
    ok = ok && magnitude <= 0xFFFFFFFFu;
    value = negative ? -static_cast<int64_t>(magnitude) : static_cast<int64_t>(magnitude);
    return ok;
}

// addresses are hexadecimal, with or without 0x
static bool parseAddress(QString text, uint32_t& value)
{
    if (text.startsWith("0x")) text.remove(0, 2);
    bool ok = false;
    value = text.toUInt(&ok, 16);
    return ok;
}

static bool encode(const Entry& e, char kind, const QString& text, uint32_t address, uint32_t& i, QString& error)
{
    int64_t value = 0;
    uint32_t target = 0;
    int reg = 0;
    auto fail = [&](const QString& why) { error = why + ": '" + text + "'"; return false; };
    auto put = [&](uint32_t bits, int shift) { i |= bits << shift; return true; };

    switch (kind)
    {
    case 'd': case 's': case 't':
        if ((reg = registerNumber(text)) < 0) return fail("Not a register");
        return put(reg, kind == 'd' ? 11 : kind == 's' ? 21 : 16);
    case 'D': case 'S': case 'T': case 'C':
        if ((reg = fpuNumber(text)) < 0) return fail("Not an FPU register");
        return put(reg, kind == 'D' ? 6 : kind == 'T' ? 16 : 11);
    case 'c':
        for (reg = 0; reg < 32 && text != Cop0Names[reg]; reg++) {}
        if (reg == 32 && (reg = registerNumber(text)) < 0) return fail("Not a COP0 register");
        return put(reg, 11);
    case 'a':
        if (!parseNumber(text, value) || value < 0 || value > 31) return fail("Shift must be 0 to 31");
        return put(static_cast<uint32_t>(value), 6);
    case 'k':
        if (!parseNumber(text, value) || value < 0 || value > 31) return fail("Operation must be 0 to 31");
        return put(static_cast<uint32_t>(value), 16);
    case 'x':
        if (!parseNumber(text, value) || value < 0 || value > codeMask(e)) return fail("Code is out of range");
        return put(static_cast<uint32_t>(value), 6);
    case 'i':
        if (!parseNumber(text, value) || value < -0x8000 || value > 0xFFFF) return fail("Not a 16-bit number");
        return put(static_cast<uint32_t>(value) & 0xFFFF, 0);
    case 'u':
        if (!parseNumber(text, value) || value < 0 || value > 0xFFFF) return fail("Not an unsigned 16-bit number");
        return put(static_cast<uint32_t>(value), 0);
    case 'o':
    {
        const int open = text.indexOf('(');
        if (open < 0 || !text.endsWith(')')) return fail("Expected offset(register)");
        const QString offset = text.left(open).trimmed();
        if (!offset.isEmpty() && (!parseNumber(offset, value) || value < -0x8000 || value > 0xFFFF))
            return fail("Not a 16-bit offset");
        if ((reg = registerNumber(text.mid(open + 1, text.size() - open - 2).trimmed())) < 0) return fail("Not a register");
        i |= static_cast<uint32_t>(value) & 0xFFFF;
        return put(reg, 21);
    }
    case 'p':
    {
        if (!parseAddress(text, target) || (target & 3)) return fail("Not an address");
        // the CPU's addresses wrap
        const int32_t distance = static_cast<int32_t>(target - (address + 4)) / 4;
        if (distance < -0x8000 || distance > 0x7FFF) return fail("Branch target is out of range");
        return put(static_cast<uint32_t>(distance) & 0xFFFF, 0);
    }
    case 'j':
        if (!parseAddress(text, target) || (target & 3)) return fail("Not an address");
        if ((target & 0xF0000000) != ((address + 4) & 0xF0000000)) return fail("Jump target is out of range");
        return put((target >> 2) & 0x03FFFFFF, 0);
    default:
        return fail("Unexpected operand");
    }
}

bool assemble(const QString& text, uint32_t address, uint32_t& instruction, QString& error)
{
    error.clear();
    const QString line = text.simplified().toLower();
    if (line.isEmpty())
    {
        error = "No instruction";
        return false;
    }
    QString mnemonic = line.section(' ', 0, 0);
    QStringList args = line.section(' ', 1).split(',', Qt::SkipEmptyParts);
    for (QString& arg : args)
        arg = arg.trimmed();

    if (mnemonic == "nop" && args.isEmpty())
    {
        instruction = 0;
        return true;
    }
    if (mnemonic == ".word")
    {
        uint32_t word = 0;
        if (args.size() != 1 || !parseAddress(args[0], word))
        {
            error = "Expected: .word <hexadecimal>";
            return false;
        }
        instruction = word;
        return true;
    }

    // shorthands
    if (mnemonic == "b" && args.size() == 1)          { mnemonic = "beq"; args = { "zero", "zero", args[0] }; }
    else if (mnemonic == "bal" && args.size() == 1)   { mnemonic = "bgezal"; args = { "zero", args[0] }; }
    else if (mnemonic == "beqz" && args.size() == 2)  { mnemonic = "beq"; args.insert(1, "zero"); }
    else if (mnemonic == "bnez" && args.size() == 2)  { mnemonic = "bne"; args.insert(1, "zero"); }
    else if (mnemonic == "move" && args.size() == 2)  { mnemonic = "or"; args << "zero"; }
    else if (mnemonic == "not" && args.size() == 2)   { mnemonic = "nor"; args << "zero"; }
    else if ((mnemonic == "neg" || mnemonic == "negu") && args.size() == 2)
    {
        mnemonic = mnemonic == "neg" ? "sub" : "subu";
        args.insert(1, "zero");
    }
    else if (mnemonic == "li" && args.size() == 2)
    {
        int64_t value = 0;
        if (!parseNumber(args[1], value) || value < -0x8000 || value > 0xFFFF)
        {
            error = "li takes a 16-bit value here: use lui and ori for more";
            return false;
        }
        mnemonic = value > 0x7FFF ? "ori" : "addiu";
        args.insert(1, "zero");
    }
    else if (mnemonic == "jalr" && args.size() == 1)  { args.prepend("ra"); }

    for (const Entry& e : Table)
    {
        if (mnemonic != QLatin1String(e.name))
            continue;
        const int operands = static_cast<int>(std::strlen(e.operands));
        // a code may be left out
        const bool noCode = operands > 0 && e.operands[operands - 1] == 'x' && args.size() == operands - 1;
        if (args.size() != operands && !noCode)
        {
            error = QString("%1 takes %2 operands").arg(mnemonic).arg(operands);
            return false;
        }
        uint32_t word = e.match;
        for (int n = 0; n < args.size(); n++)
            if (!encode(e, e.operands[n], args[n], address, word, error))
                return false;
        instruction = word;
        return true;
    }
    error = "Unknown instruction '" + mnemonic + "'";
    return false;
}

} // namespace Debugger::Mips
