/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef RMG_DIRECTOUTPUT_HPP
#define RMG_DIRECTOUTPUT_HPP

#include <cstdint>

class QWindow;

// Windows copies the pictures of an OpenGL window to the desktop before it shows
// them, which takes one to two refreshes with Intel graphics. Here the plugin draws
// into a framebuffer of ours, and a thread of its own shows the finished pictures
// through a Direct3D swap chain, which Windows can put on the screen without that
// copy. Wherever that isn't possible, in fullscreen and with other graphics cards,
// the pictures go to the window as before.
//
// All functions are called on the thread that has the plugin's OpenGL context,
// except DirectOutputGetFramebuffer, which can be called on any.

// Whether RMG-K crashed or hung last time while the graphics driver was busy with
// this. Says so only once, and belongs to the start of RMG-K, on any thread.
bool DirectOutputFailedLastTime(void);

// Makes the framebuffer. The plugin has to ask for it before its first picture.
void DirectOutputInit(QWindow* window, bool verticalSync);
void DirectOutputShutdown(void);

// The framebuffer the plugin has to draw into, 0 is the window's own.
uint32_t DirectOutputGetFramebuffer(void);

// Called when a picture is finished. When it returns false, the picture is in the
// window's back buffer and has to be shown with SwapBuffers.
bool DirectOutputShowPicture(void);

#endif // RMG_DIRECTOUTPUT_HPP
