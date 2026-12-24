#include <assert.h>
#include <cstdlib>
#include "Config.h"
#include "gDP.h"
#include "gSP.h"
#include "RSP.h"
#include "VI.h"
#include "Graphics/Context.h"
#include "DisplayWindow.h"
#include "PluginAPI.h"
#include "FrameBuffer.h"
#include "FrameBufferTransitions.h"
#include "FrameBufferSplit.h"
#include "FrameBufferLight.h"
#include "CameraSmooth.h"
#include "Combiner.h"

bool DisplayWindow::start()
{
	if (!_start())
		return false;

	graphics::ObjectHandle::defaultFramebuffer = _getDefaultFramebuffer();

	gfxContext.init();
	m_drawer._initData();
	m_buffersSwapCount = 0;

	// only query max MSAA when needed
	if (m_maxMsaa == 0) {
		m_maxMsaa = gfxContext.getMaxMSAALevel();
	}

	if (m_maxAnisotropy == 0) {
		m_maxAnisotropy = static_cast<u32>(gfxContext.getMaxAnisotropy());
	}

	return true;
}

void DisplayWindow::stop()
{
	FBTransitions_Reset();
	if (g_camSmoothMode != 0)
		CamSmooth_Reset();
	m_drawer._destroyData();
	gfxContext.destroy();
	_stop();
	// a toggle asked while paused and not applied before the ROM closed is not the next game's (not reset in
	// start(): the automatic fullscreen request can arrive before RomOpen)
	m_toggleRequests.store(0, std::memory_order_release);
}

void DisplayWindow::restart()
{
	// UI thread (settings dialog); resizeWindow takes it up on the emulation thread at the next VI
	std::lock_guard<std::mutex> lock(m_resizeMutex);
	m_pendingRestart = true;
	m_bResizeWindow.store(true, std::memory_order_release);
}

void DisplayWindow::swapBuffers()
{
	// RMG-K: a fullscreen toggle whose new size is not applied yet presents black rather than the picture at the
	// old size in a corner of the new window
	if (m_awaitResizePresents != 0 && std::chrono::steady_clock::now() >= m_awaitResizeUntil)
		m_awaitResizePresents = 0;
	if (m_awaitResizePresents != 0) {
		--m_awaitResizePresents;
		gfxContext.bindFramebuffer(graphics::bufferTarget::DRAW_FRAMEBUFFER, graphics::ObjectHandle::defaultFramebuffer);
		gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);
	}
	m_drawer.drawOSD();
	m_drawer.clearStatistics();
	_swapBuffers();
	if (!RSP.LLE) {
		if ((config.generalEmulation.hacks & hack_doNotResetOtherModeL) == 0)
			gDP.otherMode.l = 0;
		if ((config.generalEmulation.hacks & hack_doNotResetOtherModeH) == 0)
			gDP.otherMode.h = 0x0CFF;
	}
	++m_buffersSwapCount;
	gfxContext.updatePendingCombinerPrograms();
}

void DisplayWindow::setCaptureScreen(const char * const _strDirectory)
{
	::mbstowcs(m_strScreenDirectory, _strDirectory, PLUGIN_PATH_SIZE - 1);
	m_bCaptureScreen = true;
}

void DisplayWindow::saveScreenshot()
{
	if (!m_bCaptureScreen)
		return;
	_saveScreenshot();
	m_bCaptureScreen = false;
}

void DisplayWindow::saveBufferContent(FrameBuffer * _pBuffer)
{
	saveBufferContent(_pBuffer->m_FBO, _pBuffer->m_pTexture);
}

void DisplayWindow::saveBufferContent(graphics::ObjectHandle _fbo, CachedTexture *_pTexture)
{
	if (wcslen(m_strScreenDirectory) == 0) {
		api().FindPluginPath(m_strScreenDirectory);
		std::wstring pluginPath(m_strScreenDirectory);
		if (pluginPath.back() != L'/')
			pluginPath += L'/';
		::wcsncpy(m_strScreenDirectory, pluginPath.c_str(), std::min(size_t(PLUGIN_PATH_SIZE), pluginPath.length() + 1));
	}
	_saveBufferContent(_fbo, _pTexture);
}

bool DisplayWindow::changeWindow()
{
	if (m_toggleRequests.load(std::memory_order_acquire) == 0)
		return false;
	// take every request before applying them: a toggle asked from here on is applied at the next VI. Presses made
	// while no VI ran (a pause, a netplay stall, a held key's auto-repeat) are one net toggle: an even count leaves
	// the window as it is, as pressing the key that often would, without a display mode switch per press
	if ((m_toggleRequests.exchange(0, std::memory_order_acq_rel) & 1) == 0)
		return false;
	FBLight_Wake("window");
	// Toggling fullscreen keeps the GL context, so the compiled combiners stay valid.
	// Reloading them from the shader storage would stall emulation for seconds.
	// RMG-K split and lock modes: the live frame buffers outlive the rebuild (FrameBufferList::fbsHoldBuffers).
	frameBufferList().fbsHoldBuffers();
	FBLock_HoldCopies();
	m_drawer._destroyData(true);
	_changeWindow();
	updateScale();
	m_drawer._initData(true);
	FBLock_RestoreCopies();
	frameBufferList().fbsRestoreBuffers();
	// split and lock modes, should the frontend report no new size: at most 30 presents and half a second (the
	// frontend reports about 0.1 s after the toggle); other modes show the old-size picture there
	m_awaitResizePresents = FBSplit_Active() ? 30 : 0;
	m_awaitResizeUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
	return true;
}

void DisplayWindow::closeWindow()
{
	// the ROM is closed: leave fullscreen if the pending toggles come to one, and drop them. Not fullscreen: they
	// stay pending (the frontend's automatic fullscreen asks before RomOpen; stop() drops what a closed ROM left)
	if (m_toggleRequests.load(std::memory_order_acquire) == 0 || !m_bFullscreen)
		return;
	if ((m_toggleRequests.exchange(0, std::memory_order_acq_rel) & 1) == 0)
		return;
	m_drawer._destroyData();
	_changeWindow();
}


void DisplayWindow::setWindowSize(u32 _width, u32 _height)
{
	// UI thread (the frontend's resize): the latest size wins; the emulation thread compares it with the current
	// one (_settlePendingResize) and applies it at the next VI (resizeWindow)
	std::lock_guard<std::mutex> lock(m_resizeMutex);
	m_pendingWidth = _width;
	m_pendingHeight = _height;
	m_pendingSize = true;
	m_bResizeWindow.store(true, std::memory_order_release);
}

bool DisplayWindow::_settlePendingResize()
{
	// emulation thread, a request seen: a size equal to the window's current size, with no restart, needs no
	// rebuild (compared with the screen size, which the drawing is sized from, not the drawing size m_width)
	std::lock_guard<std::mutex> lock(m_resizeMutex);
	if (m_pendingSize && !m_pendingRestart && m_pendingWidth == m_screenWidth && m_pendingHeight == m_screenHeight) {
		m_pendingSize = false;
		m_bResizeWindow.store(false, std::memory_order_relaxed);
		m_awaitResizePresents = 0;	// the toggle kept the size: the picture is drawn right already
		return false;
	}
	return m_bResizeWindow.load(std::memory_order_relaxed);
}

bool DisplayWindow::resizeWindow()
{
	if (!isResizeWindow())
		return false;
	FBLight_Wake("window");
	// take the request: a size or restart asked from here on sets the flag again and is applied at the next VI
	bool restartAsked = false, sizeAsked = false;
	u32 askedWidth = 0, askedHeight = 0;
	{
		std::lock_guard<std::mutex> lock(m_resizeMutex);
		restartAsked = m_pendingRestart;
		sizeAsked = m_pendingSize;
		askedWidth = m_pendingWidth;
		askedHeight = m_pendingHeight;
		m_pendingRestart = false;
		m_pendingSize = false;
		m_bResizeWindow.store(false, std::memory_order_relaxed);
	}
	if (restartAsked) {
		_restart();		// mupen64plus: 0 x 0, keep the size, unless a size was asked too (below)
		m_bRestart = true;
	}
	if (sizeAsked) {
		m_resizeWidth = askedWidth;
		m_resizeHeight = askedHeight;
	}
	// A resize keeps the GL context, so keep the compiled combiners as in changeWindow().
	// restart() applies new settings, which may change the combiners, so rebuild them then.
	// RMG-K: the frame buffers outlive a resize as a fullscreen toggle (changeWindow), which a resize to
	// the new size follows; not new settings (restart). Split and lock modes only, as changeWindow
	const bool hold = !m_bRestart && FBSplit_Active();
	if (hold) {
		frameBufferList().fbsHoldBuffers();
		FBLock_HoldCopies();
	}
	m_drawer._destroyData(!m_bRestart);
	if (!_resizeWindow()) {
		// _start() may create a new GL context: the held buffers and copies go while the old one is current
		if (hold) {
			FBLock_RestoreCopies();
			FBLock_ClearCopies();
			frameBufferList().fbsDropHeld();
		}
		// _start() may create a new GL context, so the combiners must be rebuilt too.
		if (!m_bRestart)
			Combiner_Destroy();
		m_bRestart = true;
		if(!_start()) {
			// try again at the next VI, as when the flag stayed set until the end of a resize
			std::lock_guard<std::mutex> lock(m_resizeMutex);
			m_pendingRestart = true;
			m_bResizeWindow.store(true, std::memory_order_relaxed);
			return false;
		}
	}
	updateScale();
	const bool restore = hold && !m_bRestart;
	m_drawer._initData(!m_bRestart);
	if (restore) {
		FBLock_RestoreCopies();
		frameBufferList().fbsRestoreBuffers();
	}
	m_bRestart = false;
	m_awaitResizePresents = 0;
	return true;
}

void DisplayWindow::updateScale()
{
	if (VI.width == 0 || VI.height == 0)
		return;
	const f32 oldScaleX = m_scaleX;
	const f32 oldScaleY = m_scaleY;
	m_scaleX = static_cast<f32>(m_width) / static_cast<f32>(VI.width);
	m_scaleY = static_cast<f32>(m_height) / static_cast<f32>(VI.height);
	if (m_scaleX != oldScaleX || m_scaleY != oldScaleY) {
		gSP.changed |= CHANGED_VIEWPORT;
		gDP.changed |= CHANGED_SCISSOR;
	}
}

void DisplayWindow::_setBufferSize()
{
	m_bAdjustScreen = false;
	switch (config.frameBufferEmulation.aspect) {
	case Config::aStretch: // stretch
		m_width = m_screenWidth;
		m_height = m_screenHeight;
		break;
	case Config::a43: // force 4/3
		if (m_screenWidth * 3 / 4 > m_screenHeight) {
			m_height = m_screenHeight;
			m_width = m_screenHeight * 4 / 3;
		} else if (m_screenHeight * 4 / 3 > m_screenWidth) {
			m_width = m_screenWidth;
			m_height = m_screenWidth * 3 / 4;
		} else {
			m_width = m_screenWidth;
			m_height = m_screenHeight;
		}
		break;
	case Config::a169: // force 16/9
		if (m_screenWidth * 9 / 16 > m_screenHeight) {
			m_height = m_screenHeight;
			m_width = m_screenHeight * 16 / 9;
		} else if (m_screenHeight * 16 / 9 > m_screenWidth) {
			m_width = m_screenWidth;
			m_height = m_screenWidth * 9 / 16;
		} else {
			m_width = m_screenWidth;
			m_height = m_screenHeight;
		}
		break;
	case Config::aAdjust43: // adjust
		m_width = m_screenWidth;
		m_height = m_screenHeight;
		if (m_screenWidth * 3 / 4 > m_screenHeight) {
			f32 width43 = m_screenHeight * 4.0f / 3.0f;
			m_adjustScale = width43 / m_screenWidth;
			m_bAdjustScreen = true;
		}
		break;
	case Config::aAdjust169: // adjust
		m_width = m_screenWidth;
		m_height = m_screenHeight;
		if (m_screenWidth * 9 / 16 > m_screenHeight) {
			f32 width169 = m_screenHeight * 16.0f / 9.0f;
			m_adjustScale = width169 / m_screenWidth;
			m_bAdjustScreen = true;
		}
		break;
	default:
		assert(false && "Unknown aspect ratio");
		m_width = m_screenWidth;
		m_height = m_screenHeight;
	}
}

void DisplayWindow::readScreen(void **_pDest, long *_pWidth, long *_pHeight)
{
	_readScreen(_pDest, _pWidth, _pHeight);
}

void DisplayWindow::readScreen2(void * _dest, int * _width, int * _height, int _front)
{
	_readScreen2(_dest, _width, _height, _front);
}

u32 DisplayWindow::maxMSAALevel() const
{
	return m_maxMsaa;
}

u32 DisplayWindow::maxAnisotropy() const
{
	return m_maxAnisotropy;
}
