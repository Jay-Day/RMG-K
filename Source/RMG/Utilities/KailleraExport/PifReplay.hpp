#pragma once

#include "EmulatorProxy.hpp"
#include "KrecParser.hpp"

namespace KailleraExport
{

void InitializePifReplay(const KrecData* krecData);
void ResetPifReplayFrameSync(void);
// input records the replay has read
int GetPifReplayFrameIndex(void);
// the ports the match's paks were in at the next input record, or -1 if they
// never moved
int GetPifReplayPakMap(void);
bool IsPifReplayFinished(void);
void PifReplayCallback(struct pif* pifState);

} // namespace KailleraExport
