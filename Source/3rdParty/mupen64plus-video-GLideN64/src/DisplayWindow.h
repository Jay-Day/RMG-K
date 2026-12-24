#pragma once
#include <atomic>
#include <chrono>
#include <mutex>
#include "Types.h"
#include "GraphicsDrawer.h"

class DisplayWindow
{
public:
	virtual ~DisplayWindow() {}

	bool start();
	void stop();
	void restart();
	void swapBuffers();
	void saveScreenshot();
	void saveBufferContent(FrameBuffer * _pBuffer);
	void saveBufferContent(graphics::ObjectHandle _fbo, CachedTexture *_pTexture);
	bool changeWindow();
	bool resizeWindow();
	void closeWindow();
	void setWindowSize(u32 _width, u32 _height);
	void setCaptureScreen(const char * const _strDirectory);
	// UI thread (the core's ChangeWindow): one request per toggle; changeWindow takes all of them at a VI (their parity)
	void setToggleFullscreen() { m_toggleRequests.fetch_add(1, std::memory_order_release); }
	void readScreen(void **_pDest, long *_pWidth, long *_pHeight);
	void readScreen2(void * _dest, int * _width, int * _height, int _front);
	u32 maxMSAALevel() const;
	u32 maxAnisotropy() const;

	void updateScale();
	f32 getScaleX() const { return m_scaleX; }
	f32 getScaleY() const { return m_scaleY; }
	f32 getAdjustScale() const { return m_adjustScale; }
	u32 getBuffersSwapCount() const { return m_buffersSwapCount - m_swapsBack; }
	// RMG-K split mode: a frame that is run and drawn again counts as when it was shown (noise, checks once a frame)
	void noteKeptScreen() { ++m_buffersSwapCount; }	// a screen update that keeps the last picture counts too
	void noteShownAgain() { --m_buffersSwapCount; }	// one that shows it drawn again does not
	void setSwapsBack(u32 _swaps) { m_swapsBack = _swaps; }
	u32 getWidth() const { return m_width; }
	u32 getHeight() const { return m_height; }
	u32 getScreenWidth() const { return m_screenWidth; }
	u32 getScreenHeight() const { return m_screenHeight; }
	u32 getHeightOffset() const { return m_heightOffset; }
	bool isFullscreen() const { return m_bFullscreen; }
	bool isAdjustScreen() const { return m_bAdjustScreen; }
	// emulation thread; true while a resize or restart waits for the next VI (a size equal to the current one is
	// taken up here, so it skips no lists)
	bool isResizeWindow()
	{
		if (!m_bResizeWindow.load(std::memory_order_acquire))
			return false;
		return _settlePendingResize();
	}

	GraphicsDrawer & getDrawer() { return m_drawer; }

	static DisplayWindow & get();

protected:
	DisplayWindow() = default;

	void _setBufferSize();

	bool m_bCaptureScreen = false;
	// RMG-K: fullscreen toggles asked and not yet applied. changeWindow takes the requests before it applies the
	// toggle, so one asked meanwhile is applied at the next VI
	std::atomic<u32> m_toggleRequests{ 0 };
	// RMG-K: the frontend reports sizes (setWindowSize) and the settings dialog asks for a restart (restart) on the
	// UI thread, while resizeWindow applies them on the emulation thread. The request is written under
	// m_resizeMutex, and m_bResizeWindow is set and cleared only under it, so a size that arrives while a resize
	// is being applied waits for the next VI instead of being dropped; the per-VI and per-list check is one load.
	std::atomic<bool> m_bResizeWindow{ false };
	std::mutex m_resizeMutex;
	bool m_pendingSize = false;		// under m_resizeMutex
	bool m_pendingRestart = false;	// under m_resizeMutex
	u32 m_pendingWidth = 0;			// under m_resizeMutex
	u32 m_pendingHeight = 0;		// under m_resizeMutex
	bool m_bRestart = false;		// emulation thread only
	bool m_bFullscreen = false;
	bool m_bAdjustScreen = false;

	u32 m_buffersSwapCount = 0;
	u32 m_swapsBack = 0;
	u32 m_width = 0;
	u32 m_height = 0;
	u32 m_heightOffset = 0;
	u32 m_screenWidth = 0;
	u32 m_screenHeight = 0;
	u32 m_screenRefresh = 0;
	u32 m_resizeWidth = 0;		// emulation thread: the size _resizeWindow applies (0 x 0: keep the size)
	u32 m_resizeHeight = 0;
	// RMG-K: presents left to show black after a fullscreen toggle, until the new window size is applied
	// (the frontend reports it after the toggle; until then the picture would be drawn at the old size)
	u32 m_awaitResizePresents = 0;
	// and at most until this time: a game that presents slowly, or a frontend that never reports, gets its picture back
	std::chrono::steady_clock::time_point m_awaitResizeUntil;
	u32 m_maxMsaa = 0;
	u32 m_maxAnisotropy = 0;
	f32 m_scaleX = 0.0f;
	f32 m_scaleY = 0.0f;
	f32 m_adjustScale = 1.0f;

	wchar_t m_strScreenDirectory[PLUGIN_PATH_SIZE];

private:
	GraphicsDrawer m_drawer;

	bool _settlePendingResize();

	virtual bool _start() = 0;
	virtual void _stop() = 0;
	virtual void _restart() = 0;
	virtual void _swapBuffers() = 0;
	virtual void _saveScreenshot() = 0;
	virtual void _saveBufferContent(graphics::ObjectHandle _fbo, CachedTexture *_pTexture) = 0;
	virtual void _changeWindow() = 0;
	virtual bool _resizeWindow() = 0;
	virtual void _readScreen(void **_pDest, long *_pWidth, long *_pHeight) = 0;
	virtual void _readScreen2(void * _dest, int * _width, int * _height, int _front) = 0;
	virtual graphics::ObjectHandle _getDefaultFramebuffer() = 0;

};

inline
DisplayWindow & dwnd()
{
	return DisplayWindow::get();
}
