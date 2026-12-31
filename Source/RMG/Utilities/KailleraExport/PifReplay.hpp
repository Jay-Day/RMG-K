#pragma once

#include "EmulatorProxy.hpp"
#include "KrecParser.hpp"

namespace KailleraExport
{

void InitializePifReplay(const KrecData* krecData);
// A late joiner's replay starts from the state they joined from (inflated
// from KrecData::joinState). The first controller read hands it to the core,
// which loads it at its next safe point, and plays nothing; the first read
// after the load plays the first record, as the app's playback does. state
// must stay valid until the export ends. Call after InitializePifReplay.
void SetPifReplayJoinState(EmulatorProxy::CoreDoCommandFn doCommand, std::vector<unsigned char>* state);
// the core finished loading a state, or failed to; a failure ends the replay
void PifReplayStateLoaded(bool loaded);
// the core refused that state
bool PifReplayJoinStateFailed(void);
void ResetPifReplayFrameSync(void);
// input records the replay has read
int GetPifReplayFrameIndex(void);
// once at the end of every frame: the ports the match's paks were in for the
// next one, or -1 to leave them (as n02::playbackPakMapAtFrameEnd)
int GetPifReplayPakMapAtFrameEnd(void);
// The match unplugged the ports without a player
// (CoreNetplayControllers::PluggedPorts), and its inputs say which those are:
// the core gets them at each record read. Call after InitializePifReplay.
void SetPifReplayUnplugsPorts(EmulatorProxy::SetSessionPortsPluggedFn setPluggedPorts);
bool IsPifReplayFinished(void);
void PifReplayCallback(struct pif* pifState);

} // namespace KailleraExport
