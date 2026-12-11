#include "Replay/RdramView.hpp"
#include "m64p/Api.hpp"

#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace m64p
{
CoreApi Core;

namespace
{
bool g_MockHooked = false;
}

CoreApi::CoreApi(void)
{
    this->Unhook();
}

CoreApi::~CoreApi(void)
{
}

bool CoreApi::Unhook(void)
{
    this->Startup = nullptr;
    this->Shutdown = nullptr;
    this->AttachPlugin = nullptr;
    this->DetachPlugin = nullptr;
    this->DoCommand = nullptr;
    this->OverrideVidExt = nullptr;
    this->AddCheat = nullptr;
    this->CheatEnabled = nullptr;
    this->GetRomSettings = nullptr;
    this->GetAPIVersions = nullptr;
    this->ErrorMessage = nullptr;
    this->DebugMemGetPointer = nullptr;
    this->handle = nullptr;
    this->hooked = false;
    return true;
}

bool CoreApi::IsHooked(void)
{
    return g_MockHooked;
}
} // namespace m64p

namespace
{
int g_Failures = 0;

void Check(bool condition, const char* expr, int line)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_Failures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

struct MockCoreState
{
    void* rdramPtr = nullptr;
    std::uint32_t rdramSize = 0;
    m64p_error doCommandResult = M64ERR_SUCCESS;
    m64p_command lastCommand = M64CMD_NOP;
    m64p_dbg_memptr_type lastPtrType = M64P_DBG_PTR_PI_REG;
};

MockCoreState g_MockState;

m64p_error MockDoCommand(m64p_command command, int /*paramInt*/, void* paramPtr)
{
    g_MockState.lastCommand = command;
    if (command != M64CMD_GET_RDRAM_SIZE)
    {
        return M64ERR_INPUT_INVALID;
    }
    if (paramPtr == nullptr)
    {
        return M64ERR_INPUT_ASSERT;
    }
    if (g_MockState.doCommandResult == M64ERR_SUCCESS)
    {
        *static_cast<std::uint32_t*>(paramPtr) = g_MockState.rdramSize;
    }
    return g_MockState.doCommandResult;
}

void* MockDebugMemGetPointer(m64p_dbg_memptr_type type)
{
    g_MockState.lastPtrType = type;
    if (type != M64P_DBG_PTR_RDRAM)
    {
        return nullptr;
    }
    return g_MockState.rdramPtr;
}

void TestEmptyAndClamping()
{
    using rmgk::replay::RdramView;

    RdramView empty;
    CHECK(!empty.IsValid());
    CHECK(empty.ByteSize() == 0);
    CHECK(!empty.TranslateAddress(0x80000000u).has_value());
    CHECK(!empty.ReadU8(0x80000000u).has_value());
    CHECK(!empty.ReadU16(0x80000000u).has_value());
    CHECK(!empty.ReadU32(0x80000000u).has_value());
    CHECK(!empty.ReadS32(0x80000000u).has_value());
    CHECK(!empty.ReadF32(0x80000000u).has_value());

    RdramView nullWithSize(nullptr, 0x400000u);
    CHECK(!nullWithSize.IsValid());
    CHECK(nullWithSize.ByteSize() == 0);

    std::uint32_t words[4] = {0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u};

    RdramView subWord(words, 3);
    CHECK(!subWord.IsValid());
    CHECK(subWord.ByteSize() == 0);

    RdramView unalignedSize(words, 15);
    CHECK(unalignedSize.IsValid());
    CHECK(unalignedSize.ByteSize() == 12);
    CHECK(unalignedSize.ReadU32(0x80000008u) == 0x99AABBCCu);
    CHECK(!unalignedSize.ReadU8(0x8000000Cu).has_value());

    RdramView clamped(words, 0x01000000u);
    CHECK(clamped.IsValid());
    CHECK(clamped.ByteSize() == RdramView::kMaxRdramBytes);
}

void TestBigEndianReadsAndSegments()
{
    using rmgk::replay::RdramView;

    const float posFloat = 123.5f;
    const float negFloat = -42.25f;
    std::vector<std::uint32_t> words = {
        0x12345678u,
        0x80000000u,
        0xFFFFFFFFu,
        std::bit_cast<std::uint32_t>(posFloat),
        std::bit_cast<std::uint32_t>(negFloat),
    };

    RdramView view(words.data(), words.size() * sizeof(std::uint32_t));
    CHECK(view.IsValid());
    CHECK(view.ByteSize() == 20u);

    for (std::uint32_t base : {0x80000000u, 0xA0000000u})
    {
        CHECK(view.TranslateAddress(base + 0u) == 0u);
        CHECK(view.TranslateAddress(base + 19u) == 19u);
        CHECK(!view.TranslateAddress(base + 20u).has_value());

        // Word 0: 0x12345678 -> bytes [0x12, 0x34, 0x56, 0x78]
        CHECK(view.ReadU8(base + 0u) == 0x12u);
        CHECK(view.ReadU8(base + 1u) == 0x34u);
        CHECK(view.ReadU8(base + 2u) == 0x56u);
        CHECK(view.ReadU8(base + 3u) == 0x78u);

        CHECK(view.ReadU16(base + 0u) == 0x1234u);
        CHECK(view.ReadU16(base + 2u) == 0x5678u);
        CHECK(view.ReadU32(base + 0u) == 0x12345678u);
        CHECK(view.ReadS32(base + 0u) == 0x12345678);

        // Signed edges
        CHECK(view.ReadS32(base + 4u) == std::numeric_limits<std::int32_t>::min());
        CHECK(view.ReadS32(base + 8u) == -1);

        // Floats
        const auto f0 = view.ReadF32(base + 12u);
        const auto f1 = view.ReadF32(base + 16u);
        CHECK(f0.has_value() && *f0 == posFloat);
        CHECK(f1.has_value() && *f1 == negFloat);

        // Unaligned reads must be rejected
        CHECK(!view.ReadU16(base + 1u).has_value());
        CHECK(!view.ReadU16(base + 3u).has_value());
        CHECK(!view.ReadU32(base + 1u).has_value());
        CHECK(!view.ReadU32(base + 2u).has_value());
        CHECK(!view.ReadU32(base + 3u).has_value());
        CHECK(!view.ReadS32(base + 2u).has_value());
        CHECK(!view.ReadF32(base + 2u).has_value());
    }

    // Non-KSEG0/KSEG1 segments and addresses outside the 8 MiB window
    for (std::uint32_t badAddr : {
             0x00000000u,
             0x00000004u,
             0x7FFFFFFCu,
             0x80800000u,
             0x81000000u,
             0x9FFFFFFCu,
             0xA0800000u,
             0xBFC00000u,
             0xFFFFFFFFu,
         })
    {
        CHECK(!view.TranslateAddress(badAddr).has_value());
        CHECK(!view.ReadU8(badAddr).has_value());
        CHECK(!view.ReadU16(badAddr).has_value());
        CHECK(!view.ReadU32(badAddr).has_value());
    }
}

void Test4MiBAnd8MiBBoundaries()
{
    using rmgk::replay::RdramView;

    constexpr std::size_t k4MiB = 0x00400000u;
    constexpr std::size_t k8MiB = 0x00800000u;
    std::vector<std::uint32_t> dram(k8MiB / sizeof(std::uint32_t), 0u);
    dram[(k4MiB - 4u) >> 2] = 0xCAFEBABEu;
    dram[k4MiB >> 2] = 0xDEAD1234u;
    dram[(k8MiB - 4u) >> 2] = 0xFEEDFACEu;

    RdramView view4(dram.data(), k4MiB);
    CHECK(view4.ByteSize() == k4MiB);
    CHECK(view4.ReadU32(0x803FFFFCu) == 0xCAFEBABEu);
    CHECK(view4.ReadU16(0x803FFFFEu) == 0xBABEu);
    CHECK(view4.ReadU8(0x803FFFFFu) == 0xBEu);
    CHECK(view4.ReadU32(0xA03FFFFCu) == 0xCAFEBABEu);
    CHECK(!view4.ReadU8(0x80400000u).has_value());
    CHECK(!view4.ReadU32(0x80400000u).has_value());
    CHECK(!view4.ReadU8(0xA0400000u).has_value());

    RdramView view8(dram.data(), k8MiB);
    CHECK(view8.ByteSize() == k8MiB);
    CHECK(view8.ReadU32(0x80400000u) == 0xDEAD1234u);
    CHECK(view8.ReadU32(0x807FFFFCu) == 0xFEEDFACEu);
    CHECK(view8.ReadU16(0x807FFFFEu) == 0xFACEu);
    CHECK(view8.ReadU8(0x807FFFFFu) == 0xCEu);
    CHECK(view8.ReadU32(0xA07FFFFCu) == 0xFEEDFACEu);
    CHECK(!view8.ReadU8(0x80800000u).has_value());
    CHECK(!view8.ReadU32(0xA0800000u).has_value());
}

void TestCoreGetRdramView()
{
    using rmgk::replay::CoreGetRdramView;

    constexpr std::size_t k8MiB = 0x00800000u;
    std::vector<std::uint32_t> dram(k8MiB / sizeof(std::uint32_t), 0u);
    dram[0] = 0xA1B2C3D4u;
    dram[(k8MiB - 4u) >> 2] = 0x01020304u;

    // 1. Unhooked core -> invalid
    m64p::g_MockHooked = false;
    m64p::Core.DoCommand = MockDoCommand;
    m64p::Core.DebugMemGetPointer = MockDebugMemGetPointer;
    g_MockState = {dram.data(), 0x400000u, M64ERR_SUCCESS, M64CMD_NOP, M64P_DBG_PTR_PI_REG};
    CHECK(!CoreGetRdramView().IsValid());

    // 2. Hooked, null DoCommand -> invalid
    m64p::g_MockHooked = true;
    m64p::Core.DoCommand = nullptr;
    CHECK(!CoreGetRdramView().IsValid());

    // 3. Hooked, null DebugMemGetPointer -> invalid
    m64p::Core.DoCommand = MockDoCommand;
    m64p::Core.DebugMemGetPointer = nullptr;
    CHECK(!CoreGetRdramView().IsValid());

    // 4. DoCommand error -> invalid
    m64p::Core.DebugMemGetPointer = MockDebugMemGetPointer;
    g_MockState.doCommandResult = M64ERR_NOT_INIT;
    CHECK(!CoreGetRdramView().IsValid());
    CHECK(g_MockState.lastCommand == M64CMD_GET_RDRAM_SIZE);

    // 5. Stopped emulation (size == 0) -> invalid
    g_MockState.doCommandResult = M64ERR_SUCCESS;
    g_MockState.rdramSize = 0;
    CHECK(!CoreGetRdramView().IsValid());

    // 6. Null RDRAM pointer -> invalid
    g_MockState.rdramSize = 0x400000u;
    g_MockState.rdramPtr = nullptr;
    CHECK(!CoreGetRdramView().IsValid());
    CHECK(g_MockState.lastPtrType == M64P_DBG_PTR_RDRAM);

    // 7. Valid 4 MiB RDRAM
    g_MockState.rdramPtr = dram.data();
    g_MockState.rdramSize = 0x400000u;
    const auto view4 = CoreGetRdramView();
    CHECK(view4.IsValid());
    CHECK(view4.ByteSize() == 0x400000u);
    CHECK(view4.ReadU32(0x80000000u) == 0xA1B2C3D4u);
    CHECK(!view4.ReadU32(0x807FFFFCu).has_value());

    // 8. Valid 8 MiB RDRAM
    g_MockState.rdramSize = 0x800000u;
    const auto view8 = CoreGetRdramView();
    CHECK(view8.IsValid());
    CHECK(view8.ByteSize() == 0x800000u);
    CHECK(view8.ReadU32(0x807FFFFCu) == 0x01020304u);
}

void TestCoreGetRdramViewAfterStop()
{
    using rmgk::replay::CoreGetRdramView;
    using rmgk::replay::CoreGetRdramViewAfterStop;

    std::vector<std::uint32_t> dram(0x400000u / sizeof(std::uint32_t), 0u);
    dram[0] = 0xA1B2C3D4u;

    // The core reports size 0 once its run loop has returned, but still hands out the pointer.
    m64p::g_MockHooked = true;
    m64p::Core.DoCommand = MockDoCommand;
    m64p::Core.DebugMemGetPointer = MockDebugMemGetPointer;
    g_MockState = {dram.data(), 0u, M64ERR_SUCCESS, M64CMD_NOP, M64P_DBG_PTR_PI_REG};
    CHECK(!CoreGetRdramView().IsValid());

    const auto view = CoreGetRdramViewAfterStop(0x400000u);
    CHECK(view.IsValid());
    CHECK(view.ByteSize() == 0x400000u);
    CHECK(view.ReadU32(0x80000000u) == 0xA1B2C3D4u);
    CHECK(g_MockState.lastPtrType == M64P_DBG_PTR_RDRAM);

    // Without a remembered size, a null pointer, or hooks, the view stays invalid.
    CHECK(!CoreGetRdramViewAfterStop(0).IsValid());
    g_MockState.rdramPtr = nullptr;
    CHECK(!CoreGetRdramViewAfterStop(0x400000u).IsValid());
    g_MockState.rdramPtr = dram.data();
    m64p::Core.DebugMemGetPointer = nullptr;
    CHECK(!CoreGetRdramViewAfterStop(0x400000u).IsValid());
    m64p::Core.DebugMemGetPointer = MockDebugMemGetPointer;
    m64p::g_MockHooked = false;
    CHECK(!CoreGetRdramViewAfterStop(0x400000u).IsValid());
}
} // namespace

int main()
{
    TestEmptyAndClamping();
    TestBigEndianReadsAndSegments();
    Test4MiBAnd8MiBBoundaries();
    TestCoreGetRdramView();
    TestCoreGetRdramViewAfterStop();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_rdram_view: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_rdram_view: all checks passed\n");
    return EXIT_SUCCESS;
}
