/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Error.hpp"

#include "Library.hpp"

#include <mutex>
#include <utility>

//
// Local Variables
//

static std::mutex  l_ErrorMutex; // any thread can set the error
static std::string l_ErrorMessage;

//
// Exported Functions
//

void CoreSetError(std::string error)
{
    const std::lock_guard<std::mutex> lock(l_ErrorMutex);
    l_ErrorMessage = std::move(error);
}

CORE_EXPORT std::string CoreGetError(void)
{
    const std::lock_guard<std::mutex> lock(l_ErrorMutex);
    return l_ErrorMessage;
}
