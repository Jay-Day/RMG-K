#include "PifReplay.hpp"

#include <RMG-Core/NetplayControllers.hpp>

#include <cstring>

namespace KailleraExport
{

enum
{
    JCMD_STATUS = 0x00,
    JCMD_CONTROLLER_READ = 0x01,
    JCMD_PAK_READ = 0x02,
    JCMD_PAK_WRITE = 0x03,
    JCMD_RESET = 0xFF
};

// m64p_rollback_state, and the checksum that asks the core to load it at its
// next safe point instead of in the middle of this PIF read
struct RollbackLoadState
{
    unsigned char* buffer;
    int len;
    int checksum;
    int frame;
};
static constexpr int kRollbackLoadDeferSentinel = 0x44454645; // 'DEFE'

static const KrecData* s_KrecData = nullptr;
static int s_InputFrameIndex = 0;
static int s_FramesSinceInput = 0; // frames that ended since the one that read it
static bool s_SyncedThisFrame = false;
static bool s_ReplayFinished = false;
static uint32_t s_CachedInput[4] = {};
static int s_CachedNumPlayers = 0;
static EmulatorProxy::CoreDoCommandFn s_DoCommand = nullptr;
static std::vector<unsigned char>* s_JoinState = nullptr;
static bool s_JoinStateLoading = false; // queued in the core
static bool s_JoinStateFailed = false;
static EmulatorProxy::SetSessionPortsPluggedFn s_SetPluggedPorts = nullptr;

void InitializePifReplay(const KrecData* krecData)
{
    s_KrecData = krecData;
    s_InputFrameIndex = 0;
    s_FramesSinceInput = 0;
    s_SyncedThisFrame = false;
    s_ReplayFinished = false;
    s_CachedNumPlayers = 0;
    memset(s_CachedInput, 0, sizeof(s_CachedInput));
    s_DoCommand = nullptr;
    s_JoinState = nullptr;
    s_JoinStateLoading = false;
    s_JoinStateFailed = false;
    s_SetPluggedPorts = nullptr;
}

void SetPifReplayUnplugsPorts(EmulatorProxy::SetSessionPortsPluggedFn setPluggedPorts)
{
    s_SetPluggedPorts = setPluggedPorts;
}

void SetPifReplayJoinState(EmulatorProxy::CoreDoCommandFn doCommand, std::vector<unsigned char>* state)
{
    s_DoCommand = doCommand;
    s_JoinState = (state != nullptr && !state->empty()) ? state : nullptr;
}

void PifReplayStateLoaded(bool loaded)
{
    if (!s_JoinStateLoading)
    {
        return;
    }
    s_JoinStateLoading = false;
    if (!loaded)
    {
        s_JoinStateFailed = true;
        s_ReplayFinished = true;
    }
}

bool PifReplayJoinStateFailed(void)
{
    return s_JoinStateFailed;
}

void ResetPifReplayFrameSync(void)
{
    s_SyncedThisFrame = false;
}

int GetPifReplayFrameIndex(void)
{
    return s_InputFrameIndex;
}

int GetPifReplayPakMapAtFrameEnd(void)
{
    const int waited = s_FramesSinceInput++;
    int map = -1;
    if (s_KrecData != nullptr && s_KrecData->sessionControllers)
    {
        for (const KrecPakMap& change : s_KrecData->pakMaps)
        {
            if (change.record > s_InputFrameIndex ||
                (change.record == s_InputFrameIndex && change.wait > waited))
            {
                break;
            }
            map = change.map;
        }
    }
    return map;
}

bool IsPifReplayFinished(void)
{
    return s_ReplayFinished;
}

void PifReplayCallback(struct pif* pifState)
{
    if (s_KrecData == nullptr || pifState == nullptr || s_ReplayFinished)
    {
        return;
    }

    int numPlayers = s_KrecData->header.numPlayers;
    if (numPlayers < 1)
    {
        numPlayers = 1;
    }
    if (numPlayers > 4)
    {
        numPlayers = 4;
    }

    // Port 1's, or any port's in a match that unplugs them, as the app's
    // playback has it.
    bool isControllerRead = false;
    for (int i = 0; i < (s_SetPluggedPorts != nullptr ? numPlayers : 1) && !isControllerRead; ++i)
    {
        isControllerRead =
            (pifState->channels[i].tx != nullptr &&
             pifState->channels[i].tx_buf != nullptr &&
             pifState->channels[i].tx_buf[0] == JCMD_CONTROLLER_READ &&
             pifState->channels[i].rx_buf != nullptr);
    }

    if (isControllerRead && !s_SyncedThisFrame)
    {
        s_SyncedThisFrame = true;

        if (s_JoinState != nullptr)
        {
            RollbackLoadState load = {s_JoinState->data(), static_cast<int>(s_JoinState->size()),
                                      kRollbackLoadDeferSentinel, 0};
            s_JoinState = nullptr;
            if (s_DoCommand == nullptr || s_DoCommand(M64CMD_ROLLBACK_LOAD_STATE, 0, &load) != M64ERR_SUCCESS)
            {
                s_JoinStateFailed = true;
                s_ReplayFinished = true;
                return;
            }
            // only queued: PifReplayStateLoaded hears how it went, and the
            // read after the load plays the first record
            s_JoinStateLoading = true;
            s_SyncedThisFrame = false;
            return;
        }

        const int bytesPerFrame = numPlayers * 4;
        const int offset = s_InputFrameIndex * bytesPerFrame;

        if (offset + bytesPerFrame <= static_cast<int>(s_KrecData->inputData.size()))
        {
            s_CachedNumPlayers = numPlayers;
            for (int i = 0; i < numPlayers; ++i)
            {
                const uint8_t* source = s_KrecData->inputData.data() + offset + i * 4;
                memcpy(&s_CachedInput[i], source, 4);
            }
            if (s_SetPluggedPorts != nullptr)
            {
                s_SetPluggedPorts(CoreTakeNetplayPluggedPorts(s_CachedInput, numPlayers));
            }
            s_InputFrameIndex++;
            s_FramesSinceInput = 0;
        }
        else
        {
            s_ReplayFinished = true;
            s_CachedNumPlayers = 0;
            memset(s_CachedInput, 0, sizeof(s_CachedInput));
            return;
        }
    }

    for (int i = 0; i < numPlayers; ++i)
    {
        if (pifState->channels[i].tx == nullptr || pifState->channels[i].rx == nullptr ||
            pifState->channels[i].tx_buf == nullptr)
        {
            continue;
        }

        // A match on its own controllers (KrecData::sessionControllers): the
        // core answered every command as the match did, paks included. Only
        // the buttons and stick come from here.
        if (s_KrecData->sessionControllers)
        {
            if (pifState->channels[i].tx_buf[0] == JCMD_CONTROLLER_READ &&
                pifState->channels[i].rx_buf != nullptr)
            {
                const uint32_t value = i < s_CachedNumPlayers ? s_CachedInput[i] : 0;
                pifState->channels[i].rx_buf[0] = static_cast<uint8_t>((value >> 24) & 0xFF);
                pifState->channels[i].rx_buf[1] = static_cast<uint8_t>((value >> 16) & 0xFF);
                pifState->channels[i].rx_buf[2] = static_cast<uint8_t>((value >> 8) & 0xFF);
                pifState->channels[i].rx_buf[3] = static_cast<uint8_t>(value & 0xFF);
            }
            continue;
        }

        *pifState->channels[i].rx &= ~0xC0;

        const uint8_t command = pifState->channels[i].tx_buf[0];
        if (command == JCMD_STATUS || command == JCMD_RESET)
        {
            if (pifState->channels[i].rx_buf != nullptr)
            {
                // As CoreStartEmulation's playback answers it: a lobby match has
                // the two bytes the other way around.
                const uint16_t type = s_KrecData->lobbyMatch ? 0x0005 : 0x0500;
                pifState->channels[i].rx_buf[0] = static_cast<uint8_t>(type >> 0);
                pifState->channels[i].rx_buf[1] = static_cast<uint8_t>(type >> 8);
                pifState->channels[i].rx_buf[2] = 0;
            }
        }
        else if (command == JCMD_CONTROLLER_READ)
        {
            if (pifState->channels[i].rx_buf != nullptr && i < s_CachedNumPlayers)
            {
                pifState->channels[i].rx_buf[0] = static_cast<uint8_t>((s_CachedInput[i] >> 24) & 0xFF);
                pifState->channels[i].rx_buf[1] = static_cast<uint8_t>((s_CachedInput[i] >> 16) & 0xFF);
                pifState->channels[i].rx_buf[2] = static_cast<uint8_t>((s_CachedInput[i] >> 8) & 0xFF);
                pifState->channels[i].rx_buf[3] = static_cast<uint8_t>(s_CachedInput[i] & 0xFF);
            }
        }
        else if (command == JCMD_PAK_READ)
        {
            if (pifState->channels[i].rx_buf != nullptr)
            {
                pifState->channels[i].rx_buf[32] = 255;
            }
        }
        else if (command == JCMD_PAK_WRITE)
        {
            if (pifState->channels[i].rx_buf != nullptr)
            {
                pifState->channels[i].rx_buf[0] = 255;
            }
        }
    }
}

} // namespace KailleraExport
