/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#ifndef CORE_DEBUGGERCONDITION_HPP
#define CORE_DEBUGGERCONDITION_HPP

#include "Library.hpp"

#include <string>

// A breakpoint's condition, such as "t1 == 5 && a0 > 0x80100000" or
// "[sp+0x10] != 0": registers by name, numbers (decimal or 0x hex), words of
// memory in brackets, + - &, the comparisons, && || and parentheses. Values
// are signed 32-bit. && and || stop as soon as the answer is known, so that
// "a0 != 0 && [a0] == 5" doesn't read through a null pointer.

// false with a reason when the text can't be understood
CORE_EXPORT bool CoreDebugCheckCondition(const std::string& condition, std::string& error);

// Whether the game should halt: true too when it can't be worked out, so
// that a condition that reads unmapped memory is noticed.
bool CoreDebugEvaluateCondition(const std::string& condition);

#endif // CORE_DEBUGGERCONDITION_HPP
