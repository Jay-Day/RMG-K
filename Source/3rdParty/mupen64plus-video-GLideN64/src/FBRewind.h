#ifndef FBREWIND_H
#define FBREWIND_H

struct FrameBuffer;
struct DepthBuffer;

// RMG-K split and lock modes: pictures as they were before a frame first drew into them, kept on the GPU for the
// frames a rollback can reach, so a re-run that draws for real (FBSplit_FullRerun) starts from the right ones.
// Only while the game reads its main buffers. Not with multisampling. At most 256 MB, or what kPictures of the largest
// ones take, up to 384 MB; less when the GPU has no room.

// frame _frame is about to draw into the buffer for the first time (its earlier draws were up to m_fbsFrame).
// _new: it was just made, so it goes when the frame runs again
void FBRewind_Keep(FrameBuffer & _buffer, int _frame, bool _new);
// the same for the depth; _clear: it is about to be cleared
void FBRewind_KeepDepth(DepthBuffer & _depth, const FrameBuffer & _user, int _frame, bool _clear);
// Every picture kept in _frame or later goes back into its buffer: they are as they were when _frame started. When
// there was no room for pictures of _frame, they are as they were when the first frame after it started that has all
// of its pictures. Returns that frame
int FBRewind_Restore(int _frame);
// pictures of frames before _oldest are not needed any more
void FBRewind_Trim(int _oldest);
void FBRewind_Clear();

#endif // FBREWIND_H
