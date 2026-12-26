#ifndef ZSORTBOSS_H
#define ZSORTBOSS_H

void ZSortBOSS_Init();
// RMG-K: what the microcode keeps between commands, for rollback states
unsigned int ZSortBOSS_StateSize();
void ZSortBOSS_SaveState(void * _out);
void ZSortBOSS_LoadState(const void * _in);

#endif // ZSORTBOSS_H
