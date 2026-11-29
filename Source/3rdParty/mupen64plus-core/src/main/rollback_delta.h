#ifndef M64P_MAIN_ROLLBACK_DELTA_H
#define M64P_MAIN_ROLLBACK_DELTA_H

#include <stdint.h>

/* Delta rollback saves. GekkoNet saves the machine every frame and loads one of
 * the last few saves on a rollback, but a frame only writes a hundred or so of
 * RDRAM's 2048 pages. A delta save keeps, as an undo record here, the previous
 * contents of the pages written since the save before it (the OS tracks the
 * writes, see mem_base_rdram_written_pages), and the state gets a token where
 * the 8 MB of RDRAM would go. A load undoes the records newer than its state.
 *
 * Delta states only work on the machine, and in the history, that saved them:
 * they are never sent anywhere, and every other kind of state stays a full one.
 *
 * RMGK_ROLLBACK_DELTA=0 turns them off (and the write tracking, see
 * init_mem_base). RMGK_ROLLBACK_DELTA_VERIFY=1 compares all of RDRAM with the
 * history on every save and load and fails on a difference the tracking
 * missed; it also checks all compiled code after rollback loads (savestates.c). */

enum { ROLLBACK_DELTA_TOKEN_SIZE = 16 };

/* Starts delta saves over for a session whose loads go back at most max_frames
 * frames before its newest save. Returns 0 (and keeps nothing) when RDRAM
 * writes aren't tracked on this machine. */
int rollback_delta_start(int max_frames);
/* Ends delta saves and frees their memory. */
void rollback_delta_stop(void);
int rollback_delta_active(void);

/* Keeps the undo record of the save of `frame` and writes its token. Returns 0
 * on failure (reported), after which no delta state saved so far loads. */
int rollback_delta_save(const unsigned char* rdram, int frame, unsigned char* token);

/* Whether `token` names a save of `frame` whose history is still here. */
int rollback_delta_can_load(const unsigned char* token, int frame);
/* Puts RDRAM back as it was when `token` was saved (check rollback_delta_can_load
 * first), lists the pages whose contents changed in `changed` and returns how
 * many there are. */
int rollback_delta_load(unsigned char* rdram, const unsigned char* token, uint16_t* changed);

/* RDRAM was replaced by something other than a delta load (a full state, a new
 * game): no delta state saved so far can be loaded, and the next save starts
 * the history over. */
void rollback_delta_forget(void);

#endif
