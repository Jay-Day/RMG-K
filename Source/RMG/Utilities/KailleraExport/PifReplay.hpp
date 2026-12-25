#pragma once

#include "EmulatorProxy.hpp"
#include "KrecParser.hpp"

namespace KailleraExport
{

void InitializePifReplay(const KrecData* krecData);
void ResetPifReplayFrameSync(void);
// input records the replay has read
int GetPifReplayFrameIndex(void);
// once at the end of every frame: the ports the match's paks were in for the
// next one, or -1 to leave them (as n02::playbackPakMapAtFrameEnd)
int GetPifReplayPakMapAtFrameEnd(void);
bool IsPifReplayFinished(void);
void PifReplayCallback(struct pif* pifState);

} // namespace KailleraExport
