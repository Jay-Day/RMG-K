#include "GLideN64.h"
#include <math.h>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <algorithm>
#include <vector>
#include "Types.h"
#include "VI.h"
#include "N64.h"
#include "gSP.h"
#include "gDP.h"
#include "RSP.h"
#include "FrameBuffer.h"
#include "DepthBuffer.h"
#include "FrameBufferInfo.h"
#include "Config.h"
#include "Performance.h"
#include "Debugger.h"
#include "DebugDump.h"
#include "osal_keys.h"
#include "DisplayWindow.h"
#include "FrameBufferTransitions.h"
#include "FrameBufferSplit.h"
#include "FrameBufferLight.h"
#include "FBByteCmp.h"
#include "TextureFilterHandler.h"
#include "GLideNHQ/TxFilterExport.h"
#include <Graphics/Context.h>

using namespace std;

VIInfo VI;

u16 VI_GetMaxBufferHeight(u16 _width)
{
	if (_width > 320 || VI.interlaced)
		return VI.PAL ? 580 : 480;

	return VI.PAL ? 290 : 240;
}

// Only the bits VI_UpdateSize uses.
static void _sizeRegs(u32 * _regs)
{
	_regs[0] = *REG.VI_WIDTH;
	_regs[1] = *REG.VI_X_SCALE & 0xfff;
	_regs[2] = *REG.VI_Y_SCALE & 0xfff;
	_regs[3] = *REG.VI_V_START & 0x03ff03ff;
	_regs[4] = (*REG.VI_STATUS & VI_STATUS_SERRATE_ENABLED) | (*REG.VI_V_SYNC & 0x3ff) << 8;
}

bool VI_SizeRegsChanged()
{
	u32 regs[5];
	_sizeRegs(regs);
	return memcmp(regs, VI.sizeRegs, sizeof(regs)) != 0;
}

// The lines of the picture from one line of a field to its next, as far as VI_WIDTH makes them
static u32 _fieldStep()
{
	if ((*REG.VI_STATUS & VI_STATUS_SERRATE_ENABLED) == 0)
		return 1;
	f32 fullWidth = 640.0f;
	if ((*REG.VI_X_SCALE) % 512 == 0)
		fullWidth *= _FIXED2FLOAT(_SHIFTR(*REG.VI_X_SCALE, 0, 12), 10);
	if (fullWidth == 0.0f || *REG.VI_WIDTH <= fullWidth)
		return 1;
	return (u32)floorf(*REG.VI_WIDTH / fullWidth + 0.5f);
}

u32 VI_PictureWidth()
{
	return _SHIFTR(*REG.VI_WIDTH, 0, 12) / _fieldStep();
}

void VI_UpdateSize()
{
	_sizeRegs(VI.sizeRegs);
//	f32 xOffset = _FIXED2FLOAT( _SHIFTR( *REG.VI_X_SCALE, 16, 12 ), 10 );

	const u32 vScale = _SHIFTR(*REG.VI_Y_SCALE, 0, 12);
//	f32 yOffset = _FIXED2FLOAT( _SHIFTR( *REG.VI_Y_SCALE, 16, 12 ), 10 );

//	const u32 hEnd = _SHIFTR( *REG.VI_H_START, 0, 10 );
//	const u32 hStart = _SHIFTR( *REG.VI_H_START, 16, 10 );

	VI.PAL = (*REG.VI_V_SYNC & 0x3ff) > 550;

	// These are in half-lines, so shift an extra bit
	const u32 vStart = _SHIFTR( *REG.VI_V_START, 16, 10 );
	u32 vEnd = _SHIFTR(*REG.VI_V_START, 0, 10);
	if (vEnd < vStart)
		vEnd = VI.PAL ? 44 + 576 : 34 + 480;

	const bool interlacedPrev = VI.interlaced;
	if (VI.width > 0)
		VI.widthPrev = VI.width;

	VI.real_height = vEnd > vStart ? (((vEnd - vStart) >> 1) * vScale) >> 10 : 0;
	VI.width = *REG.VI_WIDTH;
	VI.interlaced = (*REG.VI_STATUS & VI_STATUS_SERRATE_ENABLED) != 0;

	if (VI.interlaced) {
		const u32 scale = _fieldStep();
		VI.width /= scale;
		VI.real_height *= scale;
		if (VI.real_height % 2 == 1)
			--VI.real_height;
	} //else if (hEnd != 0 && *REG.VI_WIDTH != 0)
		//VI.width = min((u32)floorf((hEnd - hStart)*xScale + 0.5f), *REG.VI_WIDTH);

	if (VI.PAL && (vEnd - vStart) > 478) {
		VI.height = (u32)(VI.real_height*1.0041841f);
		if (VI.height > 576)
			VI.height = VI.real_height = 576;
	} else {
		VI.height = (u32)(VI.real_height*1.0126582f);
		if (VI.height > 480)
			VI.height = VI.real_height = 480;
	}
	if (VI.height % 2 == 1)
		--VI.height;

//	const int fsaa = ((*REG.VI_STATUS) >> 8) & 3;
//	const int divot = ((*REG.VI_STATUS) >> 4) & 1;
	FrameBufferList & fbList = frameBufferList();
	FrameBuffer * pBuffer = fbList.findBuffer(VI.lastOrigin & 0xffffff);
	DepthBuffer * pDepthBuffer = pBuffer != nullptr ? pBuffer->m_pDepthBuffer : nullptr;
	const bool sizeChanged = (interlacedPrev != VI.interlaced) || (VI.width > 0 && VI.width != VI.widthPrev);
	if (config.frameBufferEmulation.enable &&
		(sizeChanged ||
		(!VI.interlaced && pDepthBuffer != nullptr && pDepthBuffer->m_width != VI.width))) {
		if (!FBSplit_Active() || config.video.multisampling != 0) {
			fbList.removeBuffers(VI.widthPrev);
			fbList.removeBuffers(VI.width);
		} else if (sizeChanged)
			fbList.fbsSizeChanged();
		depthBufferList().destroy();
		depthBufferList().init();
	}

	VI.rwidth = VI.width != 0 ? 1.0f / VI.width : 0.0f;
	VI.rheight = VI.height != 0 ? 1.0f / VI.height : 0.0f;
}

static void checkHotkeys()
{
	osal_keys_update_state();

	if (osal_is_key_pressed(KEY_G, 0x0001)) {
		SwitchDump(config.debug.dumpMode);
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkHdTexToggle], 0x0001)) {
		if (config.textureFilter.txHiresEnable == 0)
			dwnd().getDrawer().showMessage("Enable HD textures\n", Milliseconds(750));
		else
			dwnd().getDrawer().showMessage("Disable HD textures\n", Milliseconds(750));
		config.textureFilter.txHiresEnable = !config.textureFilter.txHiresEnable;
		textureCache().clear();
	}

	if (config.textureFilter.txHiresEnable != 0) {
		/* Force reload hi-res textures. Useful for texture artists */
		if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkHdTexReload], 0x0001)) {
			dwnd().getDrawer().showMessage("Reload HD textures\n", Milliseconds(750));
			if (txfilter_reloadhirestex()) {
				textureCache().clear();
			}
		}

		/* Turn on texture dump */
		if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkTexDump], 0x0001))
			textureCache().toggleDumpTex();

		if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkStrongCRC], 0x0001)) {
			if (config.textureFilter.txStrongCRC == 0)
				dwnd().getDrawer().showMessage("Enable strong CRC for textures dump\n", Milliseconds(750));
			else
				dwnd().getDrawer().showMessage("Disable strong CRC for textures dump\n", Milliseconds(750));
			config.textureFilter.txStrongCRC = !config.textureFilter.txStrongCRC;
		}
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkTexCoordBounds], 0x0001)) {
		if (config.graphics2D.enableTexCoordBounds == 0)
			dwnd().getDrawer().showMessage("Bound texrect texture coordinates on\n", Milliseconds(1000));
		else
			dwnd().getDrawer().showMessage("Bound texrect texture coordinates off\n", Milliseconds(1000));
		config.graphics2D.enableTexCoordBounds = !config.graphics2D.enableTexCoordBounds;
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkNativeResTexrects], 0x0001)) {
		static u32 s_nativeResTexrects = Config::NativeResTexrectsMode::ntOptimized;
		if (config.graphics2D.enableNativeResTexrects != Config::NativeResTexrectsMode::ntDisable) {
			s_nativeResTexrects = config.graphics2D.enableNativeResTexrects;
			config.graphics2D.enableNativeResTexrects = Config::NativeResTexrectsMode::ntDisable;
		}
		else
			config.graphics2D.enableNativeResTexrects = s_nativeResTexrects;
		if (config.graphics2D.enableNativeResTexrects == Config::NativeResTexrectsMode::ntDisable)
			dwnd().getDrawer().showMessage("Disable 2D texrects in native resolution\n", Milliseconds(1000));
		else
			dwnd().getDrawer().showMessage("Enable 2D texrects in native resolution\n", Milliseconds(1000));
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkVsync], 0x0001)) {
		config.video.verticalSync = !config.video.verticalSync;
		dwnd().stop();
		dwnd().start();
		if (config.video.verticalSync == 0)
			dwnd().getDrawer().showMessage("Disable vertical sync\n", Milliseconds(1000));
		else
			dwnd().getDrawer().showMessage("Enable vertical sync\n", Milliseconds(1000));
	}


	// RMG-K: the split frame buffer mode keeps frame buffer emulation on
	if (!FBSplit_Enabled() && osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkFBEmulation], 0x0001)) {
		config.frameBufferEmulation.enable = !config.frameBufferEmulation.enable;
		dwnd().stop();
		dwnd().start();
		if (config.frameBufferEmulation.enable == 0)
			dwnd().getDrawer().showMessage("Disable frame buffer emulation\n", Milliseconds(2000));
		else
			dwnd().getDrawer().showMessage("Enable frame buffer emulation\n", Milliseconds(1000));
	}

	if (config.frameBufferEmulation.enable != 0 &&
		osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkN64DepthCompare], 0x0001)) {
		static u32 N64DepthCompare = Config::N64DepthCompareMode::dcCompatible;
		if (config.frameBufferEmulation.N64DepthCompare != Config::N64DepthCompareMode::dcDisable) {
			N64DepthCompare = config.frameBufferEmulation.N64DepthCompare;
			config.frameBufferEmulation.N64DepthCompare = Config::N64DepthCompareMode::dcDisable;
		} else
			config.frameBufferEmulation.N64DepthCompare = N64DepthCompare;
		dwnd().stop();
		dwnd().start();
		if (config.frameBufferEmulation.N64DepthCompare == Config::N64DepthCompareMode::dcDisable)
			dwnd().getDrawer().showMessage("Disable N64 depth compare\n", Milliseconds(1000));
		else
			dwnd().getDrawer().showMessage("Enable N64 depth compare\n", Milliseconds(1000));
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkOsdVis], 0x0001)) {
		config.onScreenDisplay.vis = !config.onScreenDisplay.vis;
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkOsdFps], 0x0001)) {
		config.onScreenDisplay.fps = !config.onScreenDisplay.fps;
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkOsdPercent], 0x0001)) {
		config.onScreenDisplay.percent = !config.onScreenDisplay.percent;
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkOsdInternalResolution], 0x0001)) {
		config.onScreenDisplay.internalResolution = !config.onScreenDisplay.internalResolution;
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkOsdRenderingResolution], 0x0001)) {
		config.onScreenDisplay.renderingResolution = !config.onScreenDisplay.renderingResolution;
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkForceGammaCorrection], 0x0001)) {
		if (config.gammaCorrection.force == 0)
			dwnd().getDrawer().showMessage("Force gamma correction on\n", Milliseconds(750));
		else
			dwnd().getDrawer().showMessage("Force gamma correction off\n", Milliseconds(750));
		config.gammaCorrection.force = !config.gammaCorrection.force;
	}

	if (osal_is_key_pressed(config.hotkeys.enabledKeys[Config::hkInaccurateTexCords], 0x0001)) {
		config.generalEmulation.enableInaccurateTextureCoordinates = !config.generalEmulation.enableInaccurateTextureCoordinates;
		dwnd().stop();
		dwnd().start();
		if (config.generalEmulation.enableInaccurateTextureCoordinates == 0)
			dwnd().getDrawer().showMessage("Disable inaccurate texture coordinates\n", Milliseconds(1000));
		else
			dwnd().getDrawer().showMessage("Enable inaccurate texture coordinates\n", Milliseconds(1000));
	}
}

void VI_UpdateScreen()
{
	// RMG-K split frame buffer mode (FrameBufferSplit.h): counts the screen
	// update when it ends, and notes the origin as a main buffer
	struct SplitViEnd { ~SplitViEnd() { FBSplit_EndVi(); } } splitViEnd;
	FBSplit_NoteOrigin(*REG.VI_ORIGIN);

	if (VI.lastOrigin == -1) // Workaround for Mupen64Plus issue with initialization
		gfxContext.isError();

	DebugMsg(DEBUG_DETAIL, "VI_UpdateScreen Origin: %08x, Old origin: %08x, width: %d\n", *REG.VI_ORIGIN, VI.lastOrigin, *REG.VI_WIDTH);

#if defined(M64P_GLIDENUI) || !defined(MUPENPLUSAPI)
	Config_TakeChanges();
#endif

	perf.increaseVICount();
	FBLight_CheckVi();
	DisplayWindow & wnd = dwnd();
	if (wnd.changeWindow())
		return;
	if (wnd.resizeWindow())
		return;
	wnd.saveScreenshot();
	g_debugger.checkDebugState();

	checkHotkeys();

	bool bVIUpdated = false;
	if (*REG.VI_ORIGIN != VI.lastOrigin) {
		VI_UpdateSize();
		bVIUpdated = true;
		wnd.updateScale();
		perf.increaseFramesCount();
	} else if (VI_SizeRegsChanged()) {
		VI_UpdateSize();
		bVIUpdated = true;
		wnd.updateScale();
	}

	if (config.frameBufferEmulation.enable) {

		FrameBuffer * pBuffer = frameBufferList().findBuffer(*REG.VI_ORIGIN & 0xffffff);
		if (FBTransitions_KeepPicture(pBuffer != nullptr))
			return;
		// RMG-K split mode: a picture of the size the screen had before, and no new one comes: as without it
		if (FBSplit_OutdatedPicture(pBuffer)) {
			frameBufferList().removeBuffer(pBuffer->m_startAddress);
			pBuffer = nullptr;
		}
		if (pBuffer == nullptr) {
			gDP.changed |= CHANGED_CPU_FB_WRITE;
		} else if (!FBInfo::fbInfo.isSupported() &&
				 (config.generalEmulation.hacks & hack_RE2) == 0 &&
				 // RMG-K diff-then-draw: a buffer with a reference gets every changed texel from RDRAM below
				 // (FBBc_DiffShown): no sampled check, no whole-buffer copy
				 !FBBc_Has(pBuffer) &&
				 !pBuffer->isValid(true)) {
			gDP.changed |= CHANGED_CPU_FB_WRITE;
			if (config.frameBufferEmulation.copyToRDRAM == 0 && (config.generalEmulation.hacks & hack_subscreen) == 0)
				pBuffer->copyRdram();
		}

		const bool bCFB = (gDP.changed&CHANGED_CPU_FB_WRITE) == CHANGED_CPU_FB_WRITE;
		bool bNeedSwap = false;
		switch (config.frameBufferEmulation.bufferSwapMode) {
		case Config::bsOnVerticalInterrupt:
			bNeedSwap = true;
			break;
		case Config::bsOnVIOriginChange:
			bNeedSwap = bCFB ? true : (*REG.VI_ORIGIN != VI.lastOrigin);
			break;
		case Config::bsOnColorImageChange:
			bNeedSwap = bCFB ? true : (gDP.colorImage.changed != 0);
			break;
		}

		// RMG-K split mode: a re-run left out what this buffer should hold: the last picture stays
		if (bNeedSwap && FBSplit_KeepScreen(pBuffer, bCFB)) {
			bNeedSwap = false;
			wnd.noteKeptScreen();
		}
		// RMG-K split mode: the held picture was drawn again (FrameBufferSplit.h)
		if (FBSplit_TakeShowAgain() && !bNeedSwap) {
			bNeedSwap = true;
			wnd.noteShownAgain();
		}

		if (bNeedSwap) {
			// RMG-K split mode: no buffer at the origin, but a picture a list
			// just finished to show (FrameBufferSplit.h): no buffer from RDRAM
			const u32 splitNoOrigin = pBuffer == nullptr && FBSplit_Active() ? FBSplit_EarlyNoOrigin() : 0;
			// RMG-K split mode: no picture for this screen there yet: the last one stays
			if (splitNoOrigin == 0 && FBSplit_NoPictureYet(pBuffer)) {
				wnd.noteKeptScreen();
				VI.lastOrigin = *REG.VI_ORIGIN;
				return;
			}
			if (bCFB && splitNoOrigin == 0) {
				if (pBuffer == nullptr || pBuffer->m_width != VI.width) {
					if (!bVIUpdated) {
						VI_UpdateSize();
						wnd.updateScale();
						bVIUpdated = true;
					}
					const u32 size = *REG.VI_STATUS & VI_STATUS_TYPE_32;
					if (VI.height > 0 && size > G_IM_SIZ_8b  && VI.width > 0)
						frameBufferList().saveBuffer(*REG.VI_ORIGIN & 0xffffff, G_IM_FMT_RGBA, size, VI.width, true);
				}
			}
//			if ((((*REG.VI_STATUS) & 3) > 0) && (gDP.colorImage.changed || bCFB)) { // Does not work in release build!!!
			// RMG-K: the screen update after a window change that restored the buffers (FrameBufferList::
			// fbsRestoredVi) copies no RDRAM over the shown buffer's picture
			const bool restored = FrameBufferList::fbsRestoredVi == FBSplit_Vi() + 1;
			if (((*REG.VI_STATUS) & VI_STATUS_TYPE_32) > 0 && splitNoOrigin == 0 && !restored) {
				if (!bVIUpdated) {
					VI_UpdateSize();
					bVIUpdated = true;
				}
				FrameBuffer_CopyFromRDRAM(*REG.VI_ORIGIN & 0xffffff, bCFB);
			}
			// RMG-K split mode: early presentation, never for a picture the
			// CPU wrote into a drawn buffer; when no buffer was at the origin,
			// only the rule for buffers no list drew into applies
			FrameBuffer * pShown = FBSplit_Active() ? frameBufferList().findBuffer(*REG.VI_ORIGIN & 0xffffff) : nullptr;
			if (bCFB && (pBuffer != nullptr || (pShown != nullptr && pShown->m_fbsLastDrawVi != 0)))
				pShown = nullptr;
			const u32 earlyOrigin = splitNoOrigin != 0 ? splitNoOrigin : FBSplit_EarlyOrigin(*REG.VI_ORIGIN, pShown);
			// the last picture stays on the screen
			const FrameBuffer * pNext = nullptr;
			if (splitNoOrigin == 0 && FBSplit_TakeHoldScreen(&pNext)) {
				FBSplit_NoteShownBuffer(pNext);
				wnd.noteKeptScreen();
				VI.lastOrigin = *REG.VI_ORIGIN;
				return;
			}
			if (FBSplit_LogOn())
				FBSplit_LogPresent(true, *REG.VI_ORIGIN, frameBufferList().findBuffer(earlyOrigin != 0 ? earlyOrigin : (*REG.VI_ORIGIN & 0xffffff)));
			// RMG-K diff-then-draw (FBByteCmp.h): what the CPU, DMA and RSP wrote into the presented buffer's RDRAM
			// since the last list, over the chip's picture
			FBBc_DiffShown(frameBufferList().findBuffer(earlyOrigin != 0 ? earlyOrigin : (*REG.VI_ORIGIN & 0xffffff)));
			frameBufferList().renderBuffer(earlyOrigin);
			FBSplit_NoteShownBuffer(frameBufferList().findBuffer(earlyOrigin != 0 ? earlyOrigin : (*REG.VI_ORIGIN & 0xffffff)));
			frameBufferList().clearBuffersChanged();
			VI.lastOrigin = *REG.VI_ORIGIN;
		} else {
			FBSplit_NoteShownBuffer(pBuffer);
		}
	} else {
		bool bNeedRender = false;
		switch (config.frameBufferEmulation.bufferSwapMode) {
		case Config::bsOnVerticalInterrupt:
			bNeedRender = true;
			break;
		case Config::bsOnVIOriginChange:
			bNeedRender = *REG.VI_ORIGIN != VI.lastOrigin;
			break;
		case Config::bsOnColorImageChange:
			bNeedRender = (gDP.changed & CHANGED_COLORBUFFER) != 0;
			break;
		}
		// RMG-K light path: the held picture was drawn again
		if (g_fbLight && FBSplit_TakeShowAgain())
			bNeedRender = true;
		if (bNeedRender) {
			const u32 lightOrigin = g_fbLight ? FBSplit_LightOrigin() : 0;
			if (FBSplit_LogOn())
				FBSplit_LogPresent(g_fbLight, *REG.VI_ORIGIN, g_fbLight ? frameBufferList().getCurrent() : nullptr);
			frameBufferList().renderBuffer(lightOrigin);
		}
		if (g_fbLight)
			FBSplit_NoteShownBuffer(frameBufferList().getCurrent());

		gDP.changed &= ~CHANGED_COLORBUFFER;
		VI.lastOrigin = *REG.VI_ORIGIN;
	}

	if (VI.lastOrigin == -1) { // Workaround for Mupen64Plus issue with initialization
		gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);
	}
}
