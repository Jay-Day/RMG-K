#ifndef DEPTHBUFFER_H
#define DEPTHBUFFER_H

#include "Types.h"
#include "Textures.h"
#include "Graphics/ObjectHandle.h"
#include "Graphics/Parameter.h"

struct FrameBuffer;

struct DepthBuffer
{
	DepthBuffer();
	~DepthBuffer();
	void initDepthImageTexture(FrameBuffer * _pBuffer);
	void initDepthBufferTexture(FrameBuffer * _pBuffer);
	CachedTexture * resolveDepthBufferTexture(FrameBuffer * _pBuffer);
	CachedTexture * copyDepthBufferTexture(FrameBuffer * _pBuffer);

	void setDepthAttachment(graphics::ObjectHandle _fbo, graphics::BufferTargetParam _target);
	void activateDepthBufferTexture(FrameBuffer * _pBuffer);

	void bindDepthImageTexture(graphics::ObjectHandle _fbo);

	u32 m_address = 0;
	u32 m_width = 0;
	bool m_cleared = false;
	// RMG-K split mode: the last session frame that used it, and whether that began with a clear (FBRewind.h)
	int m_fbsFrame = -1;
	bool m_fbsFromClear = false;

	CachedTexture *m_pDepthBufferTexture = nullptr;

	graphics::ObjectHandle m_depthRenderbuffer;
	u32 m_depthRenderbufferWidth = 0;

	CachedTexture *m_pDepthImageZTexture = nullptr;
	CachedTexture *m_pDepthImageDeltaZTexture = nullptr;
	graphics::ObjectHandle m_ZTextureClearFBO;
	graphics::ObjectHandle m_DeltaZTextureClearFBO;

	// multisampling
	CachedTexture *m_pResolveDepthBufferTexture = nullptr;
	bool m_resolved = false;

	// render to depth buffer
	graphics::ObjectHandle m_copyFBO;
	CachedTexture *m_pDepthBufferCopyTexture = nullptr;
	bool m_copied = false;

	static void copyDepthBufferTexture(FrameBuffer * _pBuffer, CachedTexture *& _pTexture, graphics::ObjectHandle _copyFBO);
	static void _initDepthBufferTexture(const FrameBuffer * _pBuffer, CachedTexture *_pTexture, bool _multisample);

private:
	static void _initDepthImageTexture(FrameBuffer * _pBuffer, CachedTexture& _cachedTexture, graphics::ObjectHandle & _clearFBO);

	void _initDepthBufferRenderbuffer(FrameBuffer * _pBuffer);
};

class DepthBufferList
{
public:
	void init();
	void destroy();
	void saveBuffer(u32 _address);
	void removeBuffer(u32 _address);
	void clearBuffer();
	void setCleared(bool _cleared);
	void fbsForgetFrames(int _frame);	// RMG-K split mode: frame _frame and later run again
	DepthBuffer *findBuffer(u32 _address);
	DepthBuffer * getCurrent() const {return m_pCurrent;}

	static DepthBufferList & get();

	const u16 * const getZLUT() const {return m_pzLUT;}

private:
	DepthBufferList();
	DepthBufferList(const DepthBufferList &) = delete;
	~DepthBufferList();

	void _createScreenSizeBuffer(u32 _address);
	void _removeOldest();

	typedef std::list<DepthBuffer> DepthBuffers;
	DepthBuffers m_list;	// the last used one first
	DepthBuffer *m_pCurrent;
	u16 * m_pzLUT;
};

inline
DepthBufferList & depthBufferList()
{
	return DepthBufferList::get();
}

void DepthBuffer_Init();
void DepthBuffer_Destroy();

#endif
