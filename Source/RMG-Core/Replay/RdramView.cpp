#define CORE_INTERNAL
#include "Replay/RdramView.hpp"

#include "Library.hpp"
#include "m64p/Api.hpp"

#include <cstdint>

namespace rmgk::replay
{
CORE_EXPORT RdramView CoreGetRdramView(void) noexcept
{
    if (!m64p::Core.IsHooked() ||
        m64p::Core.DebugMemGetPointer == nullptr ||
        m64p::Core.DoCommand == nullptr)
    {
        return RdramView();
    }

    std::uint32_t rdramSize = 0;
    if (m64p::Core.DoCommand(M64CMD_GET_RDRAM_SIZE, 0, &rdramSize) != M64ERR_SUCCESS ||
        rdramSize == 0)
    {
        return RdramView();
    }

    const void* dram = m64p::Core.DebugMemGetPointer(M64P_DBG_PTR_RDRAM);
    if (dram == nullptr)
    {
        return RdramView();
    }

    return RdramView(static_cast<const std::uint32_t*>(dram), rdramSize);
}

CORE_EXPORT RdramView CoreGetRdramViewAfterStop(std::size_t byteSize) noexcept
{
    if (byteSize == 0 || !m64p::Core.IsHooked() || m64p::Core.DebugMemGetPointer == nullptr)
    {
        return RdramView();
    }

    const void* dram = m64p::Core.DebugMemGetPointer(M64P_DBG_PTR_RDRAM);
    if (dram == nullptr)
    {
        return RdramView();
    }

    return RdramView(static_cast<const std::uint32_t*>(dram), byteSize);
}
} // namespace rmgk::replay
