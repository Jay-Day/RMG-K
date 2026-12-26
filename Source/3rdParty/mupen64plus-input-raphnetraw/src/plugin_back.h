#ifndef _plugin_back_h__
#define _plugin_back_h__

#include "polling_mode.h"
#include <stdint.h>

/* Those match mupen64plus levels */
#define PB_MSG_ERROR	1
#define PB_MSG_WARNING	2
#define PB_MSG_INFO		3
#define PB_MSG_STATUS	4
#define PB_MSG_VERBOSE	5

typedef void (*pb_debugFunc)(int level, const char *message, ...);

int pb_init(pb_debugFunc debugFn);
int pb_shutdown(void);
int pb_scanControllers(int pollingMode);
void pb_pauseMonitoring(int pause);
void pb_setHealthCallback(void (*callback)(int));
int pb_usesRawData(int control);
int pb_getKeys(int Control, unsigned int *Keys);
void pb_getKeysBatch(unsigned int channels, unsigned int *keys);
typedef void (*pb_hint_callback)(uint64_t ticket, unsigned int buttons, unsigned int revision);
typedef void (*pb_pad_sample_callback)(uint64_t ticket, uint32_t pad);
void pb_armButtonHint(int channel, uint64_t ticket, unsigned int buttons, pb_hint_callback publish,
                      pb_pad_sample_callback sample);
/* Cached polling only: the usual time between results, how long until the
 * exchange in flight (or the next one) lands, and its usual spread. Returns 1
 * when exchanges are steady enough to wait for, otherwise 0. */
int pb_getSchedule(int channel, int *interval_us, int *due_in_us, int *margin_us);
int pb_getStateAge(int channel);
int pb_readController(int Control, unsigned char *Command);
int pb_controllerCommand(int Control, unsigned char *Command);
int pb_romOpen(void);
int pb_romClosed(void);
/* RMG-K: turns the motor of a Rumble Pak in the channel's controller on or
 * off, for a rumble pak emulated in its place (an online match's, or the
 * core's on a cached channel). Only a pak that answers as a Rumble Pak gets
 * the write. Returns 1 when it was sent, or handed to the cached worker. */
int pb_setRumble(int channel, int on);
/* RMG-K, before a game, for a cached channel (a direct channel passes the
 * game's own pak commands instead): 2 when its controller has a Rumble Pak
 * (the core emulates one in its place that drives it), 1 for another pak (a
 * Controller Pak: the game's pak commands are passed to it, while its button
 * reads still come from the cache), 0 for no pak or no clean answer. */
int pb_cachedPak(int channel);
/* RMG-K: the pak in a channel's controller as the worker last found it while
 * no game ran: -1 not known (no controller answering, or no clean answer), 0
 * none, 1 another pak than a Rumble Pak (a Controller Pak), 2 a Rumble Pak.
 * Never waits on the USB. */
int pb_getSeenPak(int channel);

#endif // _plugin_back_h__
