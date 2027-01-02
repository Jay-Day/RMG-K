/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#define CORE_INTERNAL
#include "DebuggerCondition.hpp"
#include "Debugger.hpp"

#include <cctype>
#include <cstdint>

namespace
{

const char* const kRegisters[32] = {
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
    "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "s8", "ra"
};

// Parses and evaluates in one pass. Without registers it only checks the syntax.
class Parser
{
  public:
    Parser(const std::string& text, const CoreDebugRegisters* registers) : text(text), registers(registers) {}

    bool run(int32_t& value, std::string& error)
    {
        value = either();
        skip();
        if (problem.empty() && at < text.size())
        {
            problem = "Unexpected '" + text.substr(at) + "'";
        }
        error = problem;
        return problem.empty();
    }

    bool unreadable = false;

  private:
    const std::string& text;
    const CoreDebugRegisters* registers;
    size_t at = 0;
    int depth = 0;
    int skipping = 0; // in a side of && or || that can't change the answer
    std::string problem;

    void skip()
    {
        while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at])))
        {
            at++;
        }
    }

    bool take(const char* token)
    {
        skip();
        const std::string wanted = token;
        if (text.compare(at, wanted.size(), wanted) != 0)
        {
            return false;
        }
        at += wanted.size();
        return true;
    }

    int32_t either()
    {
        int32_t value = both();
        while (problem.empty() && take("||"))
        {
            const bool decided = value != 0;
            skipping += decided;
            const int32_t other = both();
            skipping -= decided;
            value = (value != 0 || other != 0);
        }
        return value;
    }

    int32_t both()
    {
        int32_t value = comparison();
        while (problem.empty() && take("&&"))
        {
            const bool decided = value == 0;
            skipping += decided;
            const int32_t other = comparison();
            skipping -= decided;
            value = (value != 0 && other != 0);
        }
        return value;
    }

    int32_t comparison()
    {
        const int32_t left = sum();
        if (take("==")) return left == sum();
        if (take("!=")) return left != sum();
        if (take("<=")) return left <= sum();
        if (take(">=")) return left >= sum();
        if (take("<"))  return left < sum();
        if (take(">"))  return left > sum();
        if (take("="))
        {
            problem = "Use == to compare";
        }
        return left;
    }

    int32_t sum()
    {
        uint32_t value = static_cast<uint32_t>(term());
        while (problem.empty())
        {
            skip();
            if (take("+"))      value += static_cast<uint32_t>(term());
            else if (take("-")) value -= static_cast<uint32_t>(term());
            else if (text.compare(at, 2, "&&") != 0 && take("&")) value &= static_cast<uint32_t>(term());
            else break;
        }
        return static_cast<int32_t>(value);
    }

    int32_t term()
    {
        // the text comes from a file as well as the keyboard
        if (++depth > 32)
        {
            problem = "Too deeply nested";
        }
        const int32_t value = problem.empty() ? primary() : 0;
        depth--;
        return value;
    }

    int32_t primary()
    {
        if (take("-"))
        {
            return static_cast<int32_t>(0u - static_cast<uint32_t>(term()));
        }
        if (take("("))
        {
            const int32_t value = either();
            if (!take(")") && problem.empty()) problem = "Missing )";
            return value;
        }
        if (take("["))
        {
            const int32_t address = either();
            if (!take("]") && problem.empty()) problem = "Missing ]";
            uint32_t word = 0;
            if (registers != nullptr && skipping == 0 && !CoreDebugReadWord(static_cast<uint32_t>(address), word))
            {
                unreadable = true;
            }
            return static_cast<int32_t>(word);
        }

        skip();
        take("$");
        std::string name;
        while (at < text.size() && std::isalnum(static_cast<unsigned char>(text[at])))
        {
            name += static_cast<char>(std::tolower(static_cast<unsigned char>(text[at++])));
        }
        if (name.empty())
        {
            problem = "Expected a register or a number";
            return 0;
        }
        if (std::isdigit(static_cast<unsigned char>(name[0])))
        {
            return number(name);
        }

        const CoreDebugRegisters none;
        const CoreDebugRegisters& r = registers != nullptr ? *registers : none;
        if (name == "pc") return static_cast<int32_t>(r.pc);
        if (name == "hi") return static_cast<int32_t>(r.hi);
        if (name == "lo") return static_cast<int32_t>(r.lo);
        if (name == "fp") return static_cast<int32_t>(r.gpr[30]);
        for (int i = 0; i < 32; i++)
        {
            if (name == kRegisters[i])
            {
                return static_cast<int32_t>(r.gpr[i]);
            }
        }
        problem = "No register called '" + name + "'";
        return 0;
    }

    int32_t number(const std::string& digits)
    {
        const bool hex = digits.compare(0, 2, "0x") == 0;
        uint64_t value = 0;
        size_t i = hex ? 2 : 0;
        bool good = i < digits.size();
        for (; good && i < digits.size(); i++)
        {
            const char c = digits[i];
            const int digit = std::isdigit(static_cast<unsigned char>(c)) ? c - '0'
                              : (hex && c >= 'a' && c <= 'f')              ? c - 'a' + 10
                                                                           : -1;
            value = value * (hex ? 16 : 10) + static_cast<uint64_t>(digit);
            good = digit >= 0 && value <= 0xFFFFFFFFull;
        }
        if (!good)
        {
            problem = "Not a number: '" + digits + "' (hexadecimal needs 0x)";
        }
        return static_cast<int32_t>(static_cast<uint32_t>(value));
    }
};

} // namespace

CORE_EXPORT bool CoreDebugCheckCondition(const std::string& condition, std::string& error)
{
    int32_t value = 0;
    return Parser(condition, nullptr).run(value, error);
}

bool CoreDebugEvaluateCondition(const std::string& condition)
{
    if (condition.empty())
    {
        return true;
    }
    CoreDebugRegisters registers;
    if (!CoreDebugGetRegisters(registers))
    {
        return true;
    }
    Parser parser(condition, &registers);
    int32_t value = 0;
    std::string error;
    return !parser.run(value, error) || parser.unreadable || value != 0;
}
