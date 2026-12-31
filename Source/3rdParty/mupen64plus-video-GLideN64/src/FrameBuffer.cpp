#include <assert.h>
#include <math.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <list>
#include <map>
#include <memory>
#include "FrameBuffer.h"
#include "DepthBuffer.h"
#include "N64.h"
#include "RSP.h"
#include "RDP.h"
#include "gSP.h"
#include "VI.h"
#include "Textures.h"
#include "Combiner.h"
#include "Types.h"
#include "Config.h"
#include "Debugger.h"
#include "DebugDump.h"
#include "PostProcessor.h"
#include "FrameBufferInfo.h"
#include "Log.h"
#include "MemoryStatus.h"
#include "FrameBufferSplit.h"
#include "FrameBufferLight.h"
#include "FBByteCmp.h"
#include "FBDrawnRead.h"
#include "FBProv.h"
#include "FBRewind.h"
#include "FBLoadMap.h"

#include "BufferCopy/ColorBufferToRDRAM.h"
#include "BufferCopy/DepthBufferToRDRAM.h"
#include "BufferCopy/RDRAMtoColorBuffer.h"

#include <Graphics/Context.h>
#include <Graphics/Parameters.h>
#include <Graphics/ColorBufferReader.h>
#include "DisplayWindow.h"

using namespace std;
using namespace graphics;

FrameBuffer::FrameBuffer()
	: m_copyFBO(ObjectHandle::defaultFramebuffer)
	, m_ColorBufferFBO(0)
	, m_pColorBufferTexture(nullptr)
{
	static u32 s_lmNext = 0;
	m_lmId = ++s_lmNext;
	if (m_lmId == 0)
		m_lmId = ++s_lmNext;
	m_pTexture = textureCache().addFrameBufferTexture(config.video.multisampling != 0 ?
		textureTarget::TEXTURE_2D_MULTISAMPLE : textureTarget::TEXTURE_2D);
	m_FBO = gfxContext.createFramebuffer();

	if (config.frameBufferEmulation.copyDepthToMainDepthBuffer != 0)
		m_depthFBO = gfxContext.createFramebuffer();
}

FrameBuffer::~FrameBuffer()
{
	// RMG-K split mode: the RDRAM under a chip picture stays no picture after the buffer goes
	FBBc_Gone(this);
	FBDrawn_Forget(this);
	gfxContext.deleteFramebuffer(m_FBO);
	gfxContext.deleteFramebuffer(m_depthFBO);
	gfxContext.deleteFramebuffer(m_resolveFBO);
	gfxContext.deleteFramebuffer(m_SubFBO);
	if (m_copyFBO != ObjectHandle::defaultFramebuffer)
		gfxContext.deleteFramebuffer(m_copyFBO);

	textureCache().removeFrameBufferTexture(m_pTexture);
	textureCache().removeFrameBufferTexture(m_pDepthTexture);
	textureCache().removeFrameBufferTexture(m_pResolveTexture);
	textureCache().removeFrameBufferTexture(m_pSubTexture);
	textureCache().removeFrameBufferTexture(m_pFrameBufferCopyTexture);

	_destroyColorFBTexure();
}

static
void _initFrameBufferTexture(u32 _address, u16 _width, u16 _height, f32 _scale, u16 _format, u16 _size, CachedTexture *_pTexture)
{
	const FramebufferTextureFormats & fbTexFormats = gfxContext.getFramebufferTextureFormats();

	_pTexture->width = static_cast<u16>(static_cast<u32>(static_cast<f32>(_width) * _scale));
	_pTexture->height = static_cast<u16>(static_cast<u32>(static_cast<f32>(_height) * _scale));
	_pTexture->format = _format;
	_pTexture->size = _size;
	_pTexture->clampS = 1;
	_pTexture->clampT = 1;
	_pTexture->address = _address;
	_pTexture->clampWidth = _width;
	_pTexture->clampHeight = _height;
	_pTexture->frameBufferTexture = CachedTexture::fbOneSample;
	_pTexture->maskS = 0;
	_pTexture->maskT = 0;
	_pTexture->mirrorS = 0;
	_pTexture->mirrorT = 0;
	_pTexture->textureBytes = _pTexture->width * _pTexture->height;
	_pTexture->hdRatioS = _scale;
	_pTexture->hdRatioT = _scale;
	if (_size > G_IM_SIZ_8b)
		_pTexture->textureBytes *= fbTexFormats.colorFormatBytes;
	else
		_pTexture->textureBytes *= fbTexFormats.monochromeFormatBytes;
}

void FrameBuffer::_initTexture(u16 _width, u16 _height, u16 _format, u16 _size, CachedTexture *_pTexture)
{
	_initFrameBufferTexture(m_startAddress, _width, _height, m_scale, _format, _size, _pTexture);
}

static
void _setAndAttachBufferTexture(ObjectHandle _fbo, CachedTexture *_pTexture, u32 _t, bool _multisampling)
{
	const FramebufferTextureFormats & fbTexFormat = gfxContext.getFramebufferTextureFormats();
	Context::InitTextureParams initParams;
	initParams.handle = _pTexture->name;
	initParams.textureUnitIndex = textureIndices::Tex[_t];
	if (_multisampling)
		initParams.msaaLevel = config.video.multisampling;
	initParams.width = _pTexture->width;
	initParams.height = _pTexture->height;
	if (_pTexture->size > G_IM_SIZ_8b) {
		initParams.internalFormat = fbTexFormat.colorInternalFormat;
		initParams.format = fbTexFormat.colorFormat;
		initParams.dataType = fbTexFormat.colorType;
	} else {
		initParams.internalFormat = fbTexFormat.monochromeInternalFormat;
		initParams.format = fbTexFormat.monochromeFormat;
		initParams.dataType = fbTexFormat.monochromeType;
	}
	gfxContext.init2DTexture(initParams);

	if (!_multisampling) {
		Context::TexParameters texParams;
		texParams.handle = _pTexture->name;
		texParams.target = textureTarget::TEXTURE_2D;
		texParams.textureUnitIndex = textureIndices::Tex[_t];
		texParams.minFilter = textureParameters::FILTER_NEAREST;
		texParams.magFilter = textureParameters::FILTER_NEAREST;
		gfxContext.setTextureParameters(texParams);
	}

	Context::FrameBufferRenderTarget bufTarget;
	bufTarget.bufferHandle = _fbo;
	bufTarget.bufferTarget = bufferTarget::FRAMEBUFFER;
	bufTarget.attachment = bufferAttachment::COLOR_ATTACHMENT0;
	bufTarget.textureTarget = _multisampling ? textureTarget::TEXTURE_2D_MULTISAMPLE : textureTarget::TEXTURE_2D;
	bufTarget.textureHandle = _pTexture->name;
	gfxContext.addFrameBufferRenderTarget(bufTarget);
	assert(!gfxContext.isFramebufferError());
}

void FrameBuffer::_setAndAttachTexture(ObjectHandle _fbo, CachedTexture *_pTexture, u32 _t, bool _multisampling)
{
	_setAndAttachBufferTexture(_fbo, _pTexture, _t, _multisampling);
}

bool FrameBuffer::isAuxiliary() const
{
	return m_width != VI.width || m_size < G_IM_SIZ_16b;
}

float FrameBuffer::newScale() const
{
	if (isAuxiliary() && config.frameBufferEmulation.copyAuxToRDRAM != 0)
		return 1.0f;
	if (config.frameBufferEmulation.nativeResFactor != 0 && config.frameBufferEmulation.enable != 0)
		return static_cast<float>(config.frameBufferEmulation.nativeResFactor);
	return std::max(dwnd().getScaleX(), 1.0f);
}

void FrameBuffer::init(u32 _address, u16 _format, u16 _size, u16 _width, bool _cfb)
{
	FBDrawn_Forget(this);
	m_startAddress = _address;
	m_width = _width;
	m_height = _cfb ? VI.height : 1;
//	m_height = VI.height;
	m_size = _size;
	updateEndAddress();
	m_scale = newScale();
	m_cfb = _cfb;
	m_cleared = false;
	m_fingerprint = false;
	m_swapCount = dwnd().getBuffersSwapCount();
	m_fbsAllocSize = _size;

	const u16 maxHeight = VI_GetMaxBufferHeight(_width);
	_initTexture(_width, maxHeight, _format, _size, m_pTexture);

	if (config.video.multisampling != 0) {
		_setAndAttachTexture(m_FBO, m_pTexture, 0, true);
		m_pTexture->frameBufferTexture = CachedTexture::fbMultiSample;
		gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);

		m_pResolveTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
		_initTexture(_width, maxHeight, _format, _size, m_pResolveTexture);
		m_resolveFBO = gfxContext.createFramebuffer();
		_setAndAttachTexture(m_resolveFBO, m_pResolveTexture, 0, false);
		assert(!gfxContext.isFramebufferError());
		gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);

		gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, m_FBO);
	} else {
		_setAndAttachTexture(m_FBO, m_pTexture, 0, false);
		gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);
	}
}

void FrameBuffer::updateEndAddress()
{
	const u32 height = max(1U, m_height);
	m_endAddress = min(RDRAMSize, m_startAddress + (((m_width * height) << m_size >> 1) - 1));
}

inline
u32 _cutHeight(u32 _address, u32 _height, u32 _stride)
{
	if (_address > RDRAMSize)
		return 0;
	if (_address + _stride * _height > (RDRAMSize + 1))
		return (RDRAMSize + 1 - _address) / _stride;
	return _height;
}

void FrameBuffer::setBufferClearParams(u32 _fillcolor, s32 _ulx, s32 _uly, s32 _lrx, s32 _lry)
{
	m_cleared = true;
	m_clearParams.fillcolor = _fillcolor;
	m_clearParams.ulx = _ulx;
	m_clearParams.lrx = _lrx;
	m_clearParams.uly = _uly;
	m_clearParams.lry = _lry;
}

// RMG-K split mode: snapshot sampling (copyRdram, isValid): the first 16 words
// (one cache line) of every 1024
static const u32 kFbsChunkWords = 16;
static const u32 kFbsChunkStep = 1024;

// Lockstep: a word of RDRAM, from the core's shadow copy where the
// core keeps the page inaccessible (FrameBufferSplit.h)
static inline u32 _lockWord(u32 _address)
{
	const u32 page = _address >> 12;
	if (page < g_fbLockPages && g_fbLockArmed[page])
		return *reinterpret_cast<const u32*>(g_fbLockShadow + _address);
	return *reinterpret_cast<const u32*>(RDRAM + _address);
}
// The words [_address, _address + _words * 4) as the game sees them, when they lie in one
// page (one lookup for the run); else nullptr. Shadow and RDRAM share offsets.
static inline const u32 * _lockRun(u32 _address, u32 _words)
{
	const u32 page = _address >> 12;
	if (_words == 0 || ((_address + _words * 4 - 1) >> 12) != page)
		return nullptr;
	const u8 * base = page < g_fbLockPages && g_fbLockArmed[page] ? g_fbLockShadow : RDRAM;
	return reinterpret_cast<const u32*>(base + _address);
}
static const u32 kFbsSampleMinBytes = 64 * 1024;

void FrameBuffer::copyRdram()
{
	// With frame buffer emulation off nothing checks a buffer's validity
	// (isValid needs emulation on), so neither the fingerprint nor the snapshot
	// is taken: the fingerprint wrote game memory only on frames that were drawn.
	if (config.frameBufferEmulation.enable == 0)
		return;
	// RMG-K split mode: a buffer with a byte-compare reference is judged by it (diff-then-draw, FBByteCmp.h);
	// nothing reads the snapshot (VI.cpp skips isValid for it). A buffer the VI origin made (m_cfb) keeps it for
	// S2DEX's background check
	if (FBBc_Has(this) && !m_cfb)
		return;
	const u32 stride = m_width << m_size >> 1;
	const u32 height = _cutHeight(m_startAddress, m_height, stride);
	if (height == 0)
		return;

	m_cleared = false;

	const u32 dataSize = stride * height;

	// Auxiliary frame buffer
	// RMG-K split mode: no fingerprint in RDRAM. The snapshot below, which only
	// reads RDRAM, decides validity instead: the buffer is invalid once the game
	// changed the memory under it.
	if (isAuxiliary() && config.frameBufferEmulation.copyAuxToRDRAM == 0 && !FBSplit_Private()) {
		// Write small amount of data to the start of the buffer.
		// This is necessary for auxilary buffers: game can restore content of RDRAM when buffer is not needed anymore
		// Thus content of RDRAM on moment of buffer creation will be the same as when buffer becomes obsolete.
		// Validity check will see that the RDRAM is the same and thus the buffer is valid, which is false.
		const u32 twoPercent = max(4U, dataSize / 200);
		u32 start = m_startAddress >> 2;
		u32 * pData = reinterpret_cast<u32*>(RDRAM);
		for (u32 i = 0; i < twoPercent; ++i) {
			if (i < 4)
				pData[start++] = fingerprint[i];
			else
				pData[start++] = 0;
		}
		m_fingerprint = true;
		return;
	}
	// RMG-K split mode: a large buffer keeps one word in 64 only. The snapshot
	// only judges whether the game changed the memory, which in split mode
	// decides nothing but the picture.
	m_fbsSampled = FBSplit_Active() && dataSize >= kFbsSampleMinBytes;
	if (m_fbsSampled) {
		const u32 chunks = dataSize / (4 * kFbsChunkStep);
		m_RdramCopy.resize(chunks * kFbsChunkWords * 4);
		const u32 * pSrc = reinterpret_cast<const u32*>(RDRAM) + (m_startAddress >> 2);
		u32 * pDst = reinterpret_cast<u32*>(m_RdramCopy.data());
		if (g_fbLockArmed != nullptr) {
			for (u32 i = 0; i < chunks; ++i) {
				const u32 at = m_startAddress + i * kFbsChunkStep * 4;
				if (const u32 * run = _lockRun(at, kFbsChunkWords)) {
					memcpy(pDst + i * kFbsChunkWords, run, kFbsChunkWords * 4);
					continue;
				}
				for (u32 j = 0; j < kFbsChunkWords; ++j)
					pDst[i * kFbsChunkWords + j] = _lockWord(at + j * 4);
			}
			return;
		}
		for (u32 i = 0; i < chunks; ++i)
			memcpy(pDst + i * kFbsChunkWords, pSrc + i * kFbsChunkStep, kFbsChunkWords * 4);
		return;
	}
	m_RdramCopy.resize(dataSize);
	if (g_fbLockArmed != nullptr) {
		u32 * pDst = reinterpret_cast<u32*>(m_RdramCopy.data());
		for (u32 i = 0; i < (dataSize >> 2); ++i)
			pDst[i] = _lockWord(m_startAddress + i * 4);
		return;
	}
	memcpy(m_RdramCopy.data(), RDRAM + m_startAddress, dataSize);
}

void FrameBuffer::setDirty()
{
	m_cleared = false;
	m_RdramCopy.clear();
}

bool FrameBuffer::isValid(bool _forceCheck) const
{
	if (!_forceCheck) {
		if (m_validityChecked == dwnd().getBuffersSwapCount())
			return true; // Already checked
		m_validityChecked = dwnd().getBuffersSwapCount();
	}

	const u32 * const pData = reinterpret_cast<const u32*>(RDRAM);

	if (m_cleared) {
		const u32 testColor = m_clearParams.fillcolor & 0xFFFEFFFE;
		const u32 stride = m_width << m_size >> 1;
		const s32 lry = static_cast<s32>(_cutHeight(m_startAddress, static_cast<u32>(m_clearParams.lry), stride));
		if (lry == 0)
			return false;

		const u32 ci_width_in_dwords = m_width >> (3 - m_size);
		const u32 start = (m_startAddress >> 2) + static_cast<u32>(m_clearParams.uly) * ci_width_in_dwords;
		const u32 * dst = pData + start;
		u32 wrongPixels = 0;
		if (g_fbLockArmed != nullptr) {
			u32 row = start;
			for (s32 y = m_clearParams.uly; y < lry; ++y) {
				const u32 first = row + static_cast<u32>(m_clearParams.ulx);
				const u32 words = m_clearParams.lrx > m_clearParams.ulx ? static_cast<u32>(m_clearParams.lrx - m_clearParams.ulx) : 0;
				if (const u32 * run = _lockRun(first << 2, words)) {
					for (u32 x = 0; x < words; ++x)
						if ((run[x] & 0xFFFEFFFE) != testColor)
							++wrongPixels;
				} else {
					for (s32 x = m_clearParams.ulx; x < m_clearParams.lrx; ++x) {
						if ((_lockWord((row + static_cast<u32>(x)) << 2) & 0xFFFEFFFE) != testColor)
							++wrongPixels;
					}
				}
				row += ci_width_in_dwords;
			}
		} else
		for (s32 y = m_clearParams.uly; y < lry; ++y) {
			for (s32 x = m_clearParams.ulx; x < m_clearParams.lrx; ++x) {
				if ((dst[x] & 0xFFFEFFFE) != testColor)
					++wrongPixels;
			}
			dst += ci_width_in_dwords;
		}
		return wrongPixels < (m_endAddress - m_startAddress) / 400; // threshold level 1% of dwords
	} else if (m_fingerprint) {
			//check if our fingerprint is still there
			u32 start = m_startAddress >> 2;
			for (u32 i = 0; i < 4; ++i)
				if ((_lockWord((start++) << 2) & 0xFFFEFFFE) != (fingerprint[i] & 0xFFFEFFFE))
					return false;
			return true;
	} else if (!m_RdramCopy.empty() && m_fbsSampled) {
		// RMG-K split mode: the sampled words, same 1% threshold
		const u32 * pCopy = reinterpret_cast<const u32* >(m_RdramCopy.data());
		const u32 samples = static_cast<u32>(m_RdramCopy.size()) >> 2;
		const u32 * pRam = pData + (m_startAddress >> 2);
		u32 wrongPixels = 0;
		u32 at = m_startAddress;
		for (u32 i = 0; i < samples; i += kFbsChunkWords, pRam += kFbsChunkStep, pCopy += kFbsChunkWords, at += kFbsChunkStep * 4) {
			const u32 * run = g_fbLockArmed != nullptr ? _lockRun(at, kFbsChunkWords) : pRam;
			for (u32 j = 0; j < kFbsChunkWords; ++j) {
				const u32 word = run != nullptr ? run[j] : _lockWord(at + j * 4);
				if ((word & 0xFFFEFFFE) != (pCopy[j] & 0xFFFEFFFE))
					++wrongPixels;
			}
		}
		return wrongPixels < samples / 100;
	} else if (!m_RdramCopy.empty()) {
		const u32 * const pCopy = reinterpret_cast<const u32* >(m_RdramCopy.data());
		const u32 size = static_cast<u32>(m_RdramCopy.size());
		const u32 size_dwords = size >> 2;
		u32 start = m_startAddress >> 2;
		u32 wrongPixels = 0;
		for (u32 i = 0; i < size_dwords; ++i) {
			const u32 word = g_fbLockArmed != nullptr ? _lockWord(start << 2) : pData[start];
			++start;
			if ((word & 0xFFFEFFFE) != (pCopy[i] & 0xFFFEFFFE))
				++wrongPixels;
		}
		return wrongPixels < size / 400; // threshold level 1% of dwords
	}
	return true; // No data to decide
}

void FrameBuffer::resolveMultisampledTexture(bool _bForce)
{
	if (!Context::Multisampling)
		return;

	if (m_resolved && !_bForce)
		return;

	if (!m_pResolveTexture)
		return;

	Context::BlitFramebuffersParams blitParams;
	blitParams.readBuffer = m_FBO;
	blitParams.drawBuffer = m_resolveFBO;
	blitParams.srcX0 = 0;
	blitParams.srcY0 = 0;
	blitParams.srcX1 = m_pTexture->width;
	blitParams.srcY1 = m_pTexture->height;
	blitParams.dstX0 = 0;
	blitParams.dstY0 = 0;
	blitParams.dstX1 = m_pResolveTexture->width;
	blitParams.dstY1 = m_pResolveTexture->height;
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.filter = textureParameters::FILTER_NEAREST;

	gfxContext.blitFramebuffers(blitParams);

	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);

	frameBufferList().setCurrentDrawBuffer();
	m_resolved = true;
}

void FrameBuffer::copyDepthTexture()
{
	if (config.frameBufferEmulation.copyDepthToMainDepthBuffer != 0)
		DepthBuffer::copyDepthBufferTexture(this, m_pDepthTexture, m_depthFBO);
}

bool FrameBuffer::_initSubTexture(u32 _t)
{
	if (!m_SubFBO.isNotNull())
		m_SubFBO = gfxContext.createFramebuffer();

	gDPTile * pTile = gSP.textureTile[_t];
	if (pTile->lrs < pTile->uls || pTile->lrt < pTile->ult)
		return false;
	const u32 width = pTile->lrs - pTile->uls + 1;
	const u32 height = pTile->lrt - pTile->ult + 1;

	if (m_pSubTexture != nullptr) {
		if (m_pSubTexture->size == m_pTexture->size &&
			m_pSubTexture->clampWidth == width &&
			m_pSubTexture->clampHeight == height)
			return true;
		textureCache().removeFrameBufferTexture(m_pSubTexture);
	}

	m_pSubTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
	_initTexture(static_cast<u16>(width), static_cast<u16>(height), m_pTexture->format, m_pTexture->size, m_pSubTexture);

	m_pSubTexture->clampS = pTile->clamps;
	m_pSubTexture->clampT = pTile->clampt;
	m_pSubTexture->offsetS = 0.0f;
	m_pSubTexture->offsetT = 0.0f;
	m_pSubTexture->hdRatioS = m_pTexture->hdRatioS;
	m_pSubTexture->hdRatioT = m_pTexture->hdRatioT;


	_setAndAttachTexture(m_SubFBO, m_pSubTexture, _t, false);

	return true;
}

CachedTexture * FrameBuffer::_getSubTexture(u32 _t)
{
	if (!Context::BlitFramebuffer)
		return m_pTexture;

	if (!_initSubTexture(_t))
		return m_pTexture;

	s32 x0 = static_cast<s32>(m_pTexture->offsetS * m_scale);
	s32 y0 = static_cast<s32>(m_pTexture->offsetT * m_scale);
	s32 copyWidth = m_pSubTexture->width;
	if (x0 + copyWidth > m_pTexture->width)
		copyWidth = m_pTexture->width - x0;
	s32 copyHeight = m_pSubTexture->height;
	if (y0 + copyHeight > m_pTexture->height)
		copyHeight = m_pTexture->height - y0;

	ObjectHandle readFBO = m_FBO;
	if (Context::WeakBlitFramebuffer &&
			m_pTexture->frameBufferTexture == CachedTexture::fbMultiSample) {
		resolveMultisampledTexture(true);
		readFBO = m_resolveFBO;
	}

	Context::BlitFramebuffersParams blitParams;
	blitParams.readBuffer = readFBO;
	blitParams.drawBuffer = m_SubFBO;
	blitParams.srcX0 = x0;
	blitParams.srcY0 = y0;
	blitParams.srcX1 = x0 + copyWidth;
	blitParams.srcY1 = y0 + copyHeight;
	blitParams.dstX0 = 0;
	blitParams.dstY0 = 0;
	blitParams.dstX1 = copyWidth;
	blitParams.dstY1 = copyHeight;
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.filter = textureParameters::FILTER_NEAREST;

	gfxContext.blitFramebuffers(blitParams);

	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);

	frameBufferList().setCurrentDrawBuffer();

	return m_pSubTexture;
}

void FrameBuffer::_initCopyTexture()
{
	m_copyFBO = gfxContext.createFramebuffer();
	m_pFrameBufferCopyTexture = textureCache().addFrameBufferTexture(config.video.multisampling != 0 ?
		textureTarget::TEXTURE_2D_MULTISAMPLE : textureTarget::TEXTURE_2D);
	_initTexture(static_cast<u16>(m_width), VI_GetMaxBufferHeight(static_cast<u16>(m_width)),
				 m_pTexture->format, m_pTexture->size, m_pFrameBufferCopyTexture);
	_setAndAttachTexture(m_copyFBO, m_pFrameBufferCopyTexture, 0, config.video.multisampling != 0);
	if (config.video.multisampling != 0)
		m_pFrameBufferCopyTexture->frameBufferTexture = CachedTexture::fbMultiSample;
}

CachedTexture * FrameBuffer::_copyFrameBufferTexture()
{
	if (m_copied)
		return m_pFrameBufferCopyTexture;

	if (m_pFrameBufferCopyTexture == nullptr)
		_initCopyTexture();

	Context::BlitFramebuffersParams blitParams;
	blitParams.readBuffer = m_FBO;
	blitParams.drawBuffer = m_copyFBO;
	blitParams.srcX0 = 0;
	blitParams.srcY0 = 0;
	blitParams.srcX1 = m_pTexture->width;
	blitParams.srcY1 = m_pTexture->height;
	blitParams.dstX0 = 0;
	blitParams.dstY0 = 0;
	blitParams.dstX1 = m_pTexture->width;
	blitParams.dstY1 = m_pTexture->height;
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.filter = textureParameters::FILTER_NEAREST;

	gfxContext.blitFramebuffers(blitParams);

	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();

	m_copied = true;
	return m_pFrameBufferCopyTexture;
}

// RMG-K destination fetch without a texture barrier: the texture rectangle's pixels (gDP.lastTexRectInfo) and one
// around them, into the copy texture at the same place (not a whole copy: m_copied stays)
CachedTexture * FrameBuffer::_copyFrameBufferRect()
{
	if (m_pFrameBufferCopyTexture == nullptr)
		_initCopyTexture();

	const f32 scale = m_scale;
	const s32 w = static_cast<s32>(m_pTexture->width), h = static_cast<s32>(m_pTexture->height);
	const s32 x0 = std::max(0, static_cast<s32>(std::floor(gDP.lastTexRectInfo.ulx * scale)) - 1);
	const s32 y0 = std::max(0, static_cast<s32>(std::floor(gDP.lastTexRectInfo.uly * scale)) - 1);
	const s32 x1 = std::min(w, static_cast<s32>(std::ceil(gDP.lastTexRectInfo.lrx * scale)) + 1);
	const s32 y1 = std::min(h, static_cast<s32>(std::ceil(gDP.lastTexRectInfo.lry * scale)) + 1);
	if (x1 <= x0 || y1 <= y0)
		return m_pFrameBufferCopyTexture;

	Context::BlitFramebuffersParams blitParams;
	blitParams.readBuffer = m_FBO;
	blitParams.drawBuffer = m_copyFBO;
	blitParams.srcX0 = x0;
	blitParams.srcY0 = y0;
	blitParams.srcX1 = x1;
	blitParams.srcY1 = y1;
	blitParams.dstX0 = x0;
	blitParams.dstY0 = y0;
	blitParams.dstX1 = x1;
	blitParams.dstY1 = y1;
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.filter = textureParameters::FILTER_NEAREST;

	gfxContext.blitFramebuffers(blitParams);

	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
	return m_pFrameBufferCopyTexture;
}

CachedTexture * FrameBuffer::getTexture(u32 _t)
{
	const bool getDepthTexture = m_isDepthBuffer &&
								 gDP.colorImage.address == gDP.depthImageAddress &&
								 m_pDepthBuffer != nullptr &&
								 (config.generalEmulation.hacks & hack_ZeldaMM) == 0;
	CachedTexture *pTexture = getDepthTexture ? m_pDepthBuffer->m_pDepthBufferTexture : m_pTexture;
	// RMG-K destination fetch (FBLoadMap_DstFetch): the shader reads each fragment's own pixel of this texture
	const bool dstFetch = gSP.textureTile[_t]->dstFetch != 0 && !getDepthTexture && this == frameBufferList().getCurrent();
	bool barrier = Context::TextureBarrier;

	if (this == frameBufferList().getCurrent()) {
		if (barrier)
			gfxContext.textureBarrier();
		else if (Context::BlitFramebuffer)
			pTexture = getDepthTexture ? m_pDepthBuffer->copyDepthBufferTexture(this) :
				dstFetch ? _copyFrameBufferRect() : _copyFrameBufferTexture();
	}

	if (!FBLoadMap_On()) {
		// plain frame buffer emulation: the place of the tile's image address from the last load's origin (GLideN64)
		const u32 shift = (gSP.textureTile[_t]->imageAddress - m_startAddress) >> (m_size - 1);
		const u32 factor = m_width;
		if (m_loadType == LOADTYPE_TILE) {
			pTexture->offsetS = static_cast<f32>(m_loadTileOrigin.uls + (shift % factor));
			pTexture->offsetT = static_cast<f32>(m_loadTileOrigin.ult + shift / factor);
		} else {
			pTexture->offsetS = static_cast<f32>(shift % factor);
			pTexture->offsetT = static_cast<f32>(shift / factor);
		}
	} else {
		// RMG-K exact load mapping (FBLoadMap.h): the tile's place in the buffer, from the TMEM tag of the load that
		// filled it (a copy's seam padding included)
		pTexture->offsetS = gSP.textureTile[_t]->fbOffsetS;
		pTexture->offsetT = gSP.textureTile[_t]->fbOffsetT;
	}
	pTexture->hdRatioS = m_pTexture->hdRatioS;
	pTexture->hdRatioT = m_pTexture->hdRatioT;

	// (a lock copy is exactly the texture: no sub-texture, which could reach past the copy; nor for a destination
	// fetch, which reads the texture at the fragment's own place)
	if (!getDepthTexture && !m_lockCopy && !dstFetch && (gSP.textureTile[_t]->clamps == 0 || gSP.textureTile[_t]->clampt == 0))
		pTexture = _getSubTexture(_t);

	pTexture->scaleS = m_scale / static_cast<f32>(pTexture->width);
	pTexture->scaleT = m_scale / static_cast<f32>(pTexture->height);

	pTexture->shiftScaleS = calcShiftScaleS(*gSP.textureTile[_t]);
	pTexture->shiftScaleT = calcShiftScaleT(*gSP.textureTile[_t]);

	return pTexture;
}

CachedTexture * FrameBuffer::getTextureBG()
{
	CachedTexture *pTexture = m_pTexture;

	if (this == frameBufferList().getCurrent()) {
		if (Context::TextureBarrier)
			gfxContext.textureBarrier();
		else if (Context::BlitFramebuffer)
			pTexture = _copyFrameBufferTexture();
	}

	pTexture->scaleS = m_scale / static_cast<f32>(pTexture->width);
	pTexture->scaleT = m_scale / static_cast<f32>(pTexture->height);

	pTexture->shiftScaleS = 1.0f;
	pTexture->shiftScaleT = 1.0f;

	pTexture->offsetS = gSP.bgImage.imageX;
	pTexture->offsetT = gSP.bgImage.imageY;
	if (m_lockImage) {
		// a background inside a lock image starts at its own place in it
		const u32 texel = (gSP.bgImage.address - m_startAddress) >> (m_size - 1);
		pTexture->offsetS += static_cast<f32>(texel % m_width);
		pTexture->offsetT += static_cast<f32>(texel / m_width);
	}
	if (m_lockCopy) {
		// a lock copy's texture starts m_lockPad texels before the copy
		pTexture->offsetS += static_cast<f32>(m_lockPadLeft);
		pTexture->offsetT += static_cast<f32>(m_lockPadTop);
	}
	return pTexture;
}

CachedTexture * FrameBuffer::getColorFbTexture()
{
	if(m_pColorBufferTexture == nullptr ||
			m_pColorBufferTexture->width != m_width ||
			m_pColorBufferTexture->height != VI_GetMaxBufferHeight(m_width))
	{
		_destroyColorFBTexure();
		_initColorFBTexture(m_width);
	}

	return m_pColorBufferTexture;
}

graphics::ObjectHandle FrameBuffer::getColorFbFbo()
{
	return m_ColorBufferFBO;
}

const u8 * FrameBuffer::readPixels(s32 _x0, s32 _y0, u32 _width, u32 _height, u32 _size, bool _sync)
{
	return m_bufferReader->readPixels(_x0, _y0, _width, _height, _size, _sync);
}

void FrameBuffer::cleanUp()
{
	m_bufferReader->cleanUp();
}

void FrameBuffer::_initColorFBTexture(int _width)
{
	m_ColorBufferFBO = gfxContext.createFramebuffer();

	const FramebufferTextureFormats & fbTexFormat = gfxContext.getFramebufferTextureFormats();

	m_pColorBufferTexture = textureCache().addFrameBufferTexture(Context::EglImage ? textureTarget::TEXTURE_EXTERNAL : textureTarget::TEXTURE_2D);
	m_pColorBufferTexture->format = G_IM_FMT_RGBA;
	m_pColorBufferTexture->size = 2;
	m_pColorBufferTexture->clampS = 1;
	m_pColorBufferTexture->clampT = 1;
	m_pColorBufferTexture->frameBufferTexture = CachedTexture::fbOneSample;
	m_pColorBufferTexture->maskS = 0;
	m_pColorBufferTexture->maskT = 0;
	m_pColorBufferTexture->mirrorS = 0;
	m_pColorBufferTexture->mirrorT = 0;
	m_pColorBufferTexture->width = _width;
	m_pColorBufferTexture->height = VI_GetMaxBufferHeight(_width);
	m_pColorBufferTexture->textureBytes = m_pColorBufferTexture->width * m_pColorBufferTexture->height * fbTexFormat.colorFormatBytes;

	m_bufferReader.reset(gfxContext.createColorBufferReader(m_pColorBufferTexture));

	// Skip this since texture is initialized in the EGL color buffer reader
	if (!Context::EglImage)
	{
		Context::InitTextureParams params;
		params.handle = m_pColorBufferTexture->name;
		params.target = textureTarget::TEXTURE_2D;
		params.width = m_pColorBufferTexture->width;
		params.height = m_pColorBufferTexture->height;
		params.internalFormat = fbTexFormat.colorInternalFormat;
		params.format = fbTexFormat.colorFormat;
		params.dataType = fbTexFormat.colorType;
		gfxContext.init2DTexture(params);
	}

	{
		Context::TexParameters params;
		params.handle = m_pColorBufferTexture->name;
		params.target = Context::EglImage ? textureTarget::TEXTURE_EXTERNAL : textureTarget::TEXTURE_2D;
		params.textureUnitIndex = textureIndices::Tex[0];
		params.minFilter = textureParameters::FILTER_LINEAR;
		params.magFilter = textureParameters::FILTER_LINEAR;
		gfxContext.setTextureParameters(params);
	}
	{
		Context::FrameBufferRenderTarget bufTarget;
		bufTarget.bufferHandle = ObjectHandle(m_ColorBufferFBO);
		bufTarget.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
		bufTarget.attachment = bufferAttachment::COLOR_ATTACHMENT0;
		bufTarget.textureTarget = Context::EglImageFramebuffer ? textureTarget::TEXTURE_EXTERNAL : textureTarget::TEXTURE_2D;
		bufTarget.textureHandle = m_pColorBufferTexture->name;
		gfxContext.addFrameBufferRenderTarget(bufTarget);
	}

	// check if everything is OK
	assert(!gfxContext.isFramebufferError());

	gfxContext.bindFramebuffer(graphics::bufferTarget::DRAW_FRAMEBUFFER, graphics::ObjectHandle::defaultFramebuffer);
}

void FrameBuffer::_destroyColorFBTexure()
{
	m_bufferReader.reset();

	if (m_pColorBufferTexture != nullptr) {
		textureCache().removeFrameBufferTexture(m_pColorBufferTexture);
		m_pColorBufferTexture = nullptr;
	}

	if (m_ColorBufferFBO.isNotNull()) {
		gfxContext.deleteFramebuffer(m_ColorBufferFBO);
		m_ColorBufferFBO.reset();
	}
}

FrameBufferList & FrameBufferList::get()
{
	static FrameBufferList frameBufferList;
	return frameBufferList;
}

void FrameBufferList::init()
{
	 m_pCurrent = nullptr;
	 m_pCopy = nullptr;
	 gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	 m_prevColorImageHeight = 0;
	 m_overscan.init();
	 m_rdpUpdate.init();
	 m_fbsLastRdp.valid = false;
}

void FrameBufferList::destroy() {
	gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	FBLock_ClearCopies();
	FBProv_Destroy();   // RMG-K provenance: its snapshots go while the context is current
	FBLoadMap_Reset();  // RMG-K exact load mapping: the tags name these buffers
	FBSplit_ForgetKept();
	FBLight_Reset();
	m_light.clear();
	m_list.clear();
	m_fbsAside.clear();
	FBBc_Reset();       // RMG-K byte compare: no gone references or watched pages outlive the list
	FBBc_Release();     // RMG-K byte compare: the core drops its pointer to the page filter
	m_pCurrent = nullptr;
	m_pCopy = nullptr;
	m_overscan.destroy();
}

void FrameBufferList::setBufferChanged(f32 _maxY, int _fbTex, f32 _minY)
{
	gDP.colorImage.changed = TRUE;
	gDP.colorImage.height = max(gDP.colorImage.height, static_cast<u32>(_maxY));
	gDP.colorImage.height = min(gDP.colorImage.height, static_cast<u32>(gDP.scissor.lry));
	if (g_fbLight) {
		// a new picture replaces what a re-run dropped
		if (m_pCurrent != nullptr && !g_fbLightDepth && (m_lightNew || m_pCurrent->m_fbsFrame != FBSplit_RunFrame())) {
			FBSplit_BeforeDraws(m_pCurrent);
			if (m_lightNew)
				m_pCurrent->m_fbsLost = false;
			m_pCurrent->m_fbsFrame = FBSplit_RunFrame();
			m_lightNew = false;
		}
	} else if (m_pCurrent != nullptr) {
		if (m_pCurrent->m_isMainBuffer)
			m_pCurrent->m_height = max(m_pCurrent->m_height, min(gDP.colorImage.height, VI.height));
		else
			m_pCurrent->m_height = max(m_pCurrent->m_height, gDP.colorImage.height);
		m_pCurrent->m_cfb = false;
		m_pCurrent->m_changed = true;
		m_pCurrent->m_fbsOldSize = false;
		m_pCurrent->m_copiedToRdram = false;
		m_pCurrent->m_fbsLastDraw = FBSplit_Frame();
		// (a re-run that draws leaves it: the picture belongs to the same screen update as before)
		if (!FBSplit_FullRerun() || m_pCurrent->m_fbsLastDrawVi == 0)
			m_pCurrent->m_fbsLastDrawVi = FBSplit_Vi();
		m_pCurrent->m_fbsLastDrawShown = FBSplit_ShownVi();
		if (g_fbSplitDrop)
			FBSplit_NoteDropped(m_pCurrent);
		else {
			m_pCurrent->m_fbsFrame = FBSplit_RunFrame();
			m_pCurrent->m_fbsDepthClear = false;	// (gDPFillRectangle sets it)
			// (no check at the start of this list, as in a re-run that drops draws: not known)
			m_pCurrent->m_fbsPicStamp = m_pCurrent->m_bcCheckSerial == FBSplit_CallSerial() ? m_pCurrent->m_bcCheckStamp : 0;
		}
		// RMG-K drawn reads: where the chip drew (a draw a re-run drops never reaches the GPU)
		if (!g_fbSplitDrop)
			FBDrawn_ForgetDrawn(m_pCurrent, _maxY);
		if (!g_fbSplitDrop && _fbTex != -2) {
			FBDrawn_NoteDraw(m_pCurrent, _maxY);
			FBBc_NoteDraw(m_pCurrent, _maxY);	// RMG-K byte compare: the box this list drew
		} else if (_fbTex != -2) {
			FBBc_NoteDraw(m_pCurrent, _maxY, true);	// a re-run's dropped draw: clears DMA bits only
		}
		// split: what kind of draw (shown frames only; a re-run's draws are dropped)
		if (!g_fbSplitDrop && _fbTex != -2) {
			if (m_pCurrent->m_fbsKindSerial != FBSplit_CallSerial()) {
				m_pCurrent->m_fbsKindSerial = FBSplit_CallSerial();
				m_pCurrent->m_fbsFbTexDraws = 0;
				m_pCurrent->m_fbsOtherDraws = 0;
			}
			if (_fbTex < 0)
				FBLoadMap_SyncTile(gSP.textureTile[0]);
			const bool fbTex = _fbTex >= 0 ? _fbTex != 0 :
				gDP.otherMode.cycleType != G_CYC_FILL && gSP.textureTile[0] != nullptr &&
				gSP.textureTile[0]->textureMode == TEXTUREMODE_FRAMEBUFFER &&
				// RMG-K load map: a buffer the tile still has, by id
				(!FBLoadMap_On() || FBLock_TileBufferById(gSP.textureTile[0]->fbBufId, gSP.textureTile[0]->fbFromCopy != 0) != nullptr);
			if (fbTex)
				++m_pCurrent->m_fbsFbTexDraws;
			else
				++m_pCurrent->m_fbsOtherDraws;
			// (rectangles note theirs in GraphicsDrawer::drawTexturedRect)
			if (_fbTex < 0 && (fbTex || (gDP.otherMode.cycleType == G_CYC_2CYCLE && gSP.textureTile[1] != nullptr &&
				gSP.textureTile[1]->textureMode == TEXTUREMODE_FRAMEBUFFER)))
				FBSplit_NoteBufferRead();
			if (g_fbSplitWatchDepth)
				FBSplit_NoteDepthUse();
		}
		// split mode: copies in the RDRAM the chip just drew (colour, and depth when it writes depth)
		if (FBSplit_Lock() && (!FBSplit_Hidden() || FBSplit_FullRerun())) {
			const u32 stride = gDP.colorImage.width << gDP.colorImage.size >> 1;
			const u32 rows = _maxY > 0.0f ? static_cast<u32>(ceilf(_maxY)) : 0u;
			if (stride != 0 && rows != 0) {
				FBLock_ChipDrew(gDP.colorImage.address, gDP.colorImage.address + stride * rows - 1);
				if (gDP.otherMode.depthUpdate != 0 && gDP.otherMode.cycleType < G_CYC_COPY && gDP.depthImageAddress != 0 &&
					gDP.depthImageAddress != gDP.colorImage.address)
					FBLock_ChipDrew(gDP.depthImageAddress, gDP.depthImageAddress + gDP.colorImage.width * 2 * rows - 1);
			}
		}
		if (!m_fbsAside.empty())
			_fbsNoteDrawnOver(_minY, _maxY);
		FBSplit_NoteDraw();
	}
}

void FrameBufferList::clearBuffersChanged()
{
	gDP.colorImage.changed = FALSE;
	FrameBuffer * pBuffer = frameBufferList().findBuffer(*REG.VI_ORIGIN & 0xffffff);
	if (pBuffer != nullptr)
		pBuffer->m_changed = false;
}

void FrameBufferList::setCurrentDrawBuffer() const
{
	if (m_pCurrent != nullptr)
		gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, m_pCurrent->m_FBO);
	else if (!m_list.empty())
		gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, m_list.back().m_FBO);
}

// the main colour buffers as lockstep found them, before its run could draw into
// them: snapshots by id (id 0: RmgkGfxLockSnapshotSources), and the one in use
static std::map<u32, std::list<FrameBuffer>> s_lockSnaps;
static std::list<FrameBuffer> * s_lockActive = nullptr;

u32 FrameBufferList::lockMainBuffers(u32 * _out, u32 _max) const
{
	u32 n = 0;
	if (s_lockActive != nullptr) {
		// lockstep run from a snapshot: the buffers as they were when it was taken
		for (const FrameBuffer & b : *s_lockActive) {
			if (n >= _max)
				break;
			const u32 stride = b.m_width << b.m_size >> 1;
			_out[n * 5 + 0] = b.m_startAddress;
			_out[n * 5 + 1] = b.m_startAddress + stride * b.m_height;
			_out[n * 5 + 2] = b.m_width;
			_out[n * 5 + 3] = b.m_height;
			_out[n * 5 + 4] = b.m_size;
			++n;
		}
		return n;
	}
	u32 newest = 0;
	for (const FrameBuffers * pList : { &m_list, &m_light })
		for (const FrameBuffer & b : *pList)
			newest = std::max(newest, b.m_fbsLastDrawVi);
	for (const FrameBuffers * pList : { &m_list, &m_light })
	for (const FrameBuffer & b : *pList) {
		if (n >= _max)
			break;
		if (b.m_isDepthBuffer || b.m_width == 0 || b.m_height == 0 || b.m_pTexture == nullptr)
			continue;
		if (!FBSplit_IsMain(b.m_startAddress, b.m_width, b.m_size))
			continue;
		// only a buffer drawn lately holds a picture: the screen may point at
		// one nothing draws (after a reset), whose RAM the game uses otherwise.
		// Age in screen updates: hidden re-runs draw nothing and must not age it.
		// While nothing is drawn at all none ages: a crashed game draws its crash screen into one.
		if (b.m_fbsLastDraw == 0 || newest - b.m_fbsLastDrawVi > 120)
			continue;
		// nor one the CPU wrote inside since: its RAM may be data now (with the
		// lockstep store gate the CPU draws into its buffers: they stay listed),
		// unless the screen shows it
		if (b.m_fbsCpuWrote != 0 && b.m_fbsCpuWrote >= b.m_fbsLastDraw && b.m_fbsCpuWrote > b.m_fbsCpuDrew &&
			!FBSplit_StoreGate())
			continue;
		const u32 stride = b.m_width << b.m_size >> 1;
		_out[n * 5 + 0] = b.m_startAddress;
		_out[n * 5 + 1] = b.m_startAddress + stride * b.m_height;
		_out[n * 5 + 2] = b.m_width;
		_out[n * 5 + 3] = b.m_height;
		_out[n * 5 + 4] = b.m_size;
		++n;
	}
	if (g_fbLight) {
		// by address: the light path moves its picture from buffer to buffer, and the same buffers in the same order
		// cost the core nothing
		typedef std::array<u32, 5> Entry;
		static_assert(sizeof(Entry) == 5 * sizeof(u32), "five values per buffer");
		Entry * p = reinterpret_cast<Entry*>(_out);
		std::sort(p, p + n, [](const Entry & _a, const Entry & _b) { return _a[0] < _b[0]; });
	}
	return n;
}

void FrameBufferList::fbsRerunFrom(int _frame)
{
	// loading the state writes back the pages those frames had written before they drew, and a re-run that drops their
	// draws writes them again: writes newer than the stamp, but older than the picture (the frame before: the state
	// may hold its pages too)
	for (FrameBuffers * pList : { &m_list, &m_light, &m_fbsAside })
		for (FrameBuffer & b : *pList)
			if (b.m_fbsFrame >= _frame - 1)
				b.m_fbsPicStamp = 0;
}

void FrameBufferList::lockCpuWrote(const u32 * _pages, u32 _count)
{
	bool main = false;
	for (FrameBuffers * pList : { &m_list, &m_light })
		for (FrameBuffer & b : *pList)
			for (u32 i = 0; i < _count; ++i)
				if (b.m_startAddress <= (_pages[i] << 12) + 0xFFF && b.m_endAddress >= (_pages[i] << 12)) {
					b.m_fbsCpuWrote = FBSplit_Frame();
					main = main || (!b.m_isDepthBuffer && FBSplit_IsMain(b.m_startAddress, b.m_width, b.m_size));
					break;
				}
	if (main) {
		FBLight_NoteUse();
		FBLight_Wake("cpu");
	}
}

FrameBuffer * FrameBufferList::findBuffer(u32 _startAddress)
{
	for (auto iter = m_list.begin(); iter != m_list.end(); ++iter) {
		if (iter->m_startAddress <= _startAddress && iter->m_endAddress >= _startAddress) // [  {  ]
			return &(*iter);
	}
	return nullptr;
}

FrameBuffer * FrameBufferList::findById(u32 _id)
{
	for (FrameBuffers * pList : { &m_list, &m_fbsAside })
		for (FrameBuffer & b : *pList)
			if (b.m_lmId == _id)
				return &b;
	return nullptr;
}

FrameBuffer * FrameBufferList::getBuffer(u32 _startAddress)
{
	for (auto iter = m_list.begin(); iter != m_list.end(); ++iter) {
		if (iter->m_startAddress == _startAddress)
			return &(*iter);
	}
	return nullptr;
}

inline
bool isOverlapping(const FrameBuffer * _buf1, const FrameBuffer * _buf2)
{
	if (_buf1->m_endAddress < _buf2->m_endAddress && _buf1->m_width == _buf2->m_width && _buf1->m_size == _buf2->m_size) {
		const u32 diff = _buf1->m_endAddress - _buf2->m_startAddress + 1;
		const u32 stride = _buf1->m_width << _buf1->m_size >> 1;
		if ((diff % stride == 0) && (diff / stride < 5))
			return true;
		else
			return false;
	}
	return false;
}

void FrameBufferList::removeIntersections()
{
	assert(!m_list.empty());

	FrameBuffers::iterator iter = m_list.end();
	do {
		--iter;
		if (&(*iter) == m_pCurrent)
			continue;
		if (iter->m_startAddress <= m_pCurrent->m_startAddress && iter->m_endAddress >= m_pCurrent->m_startAddress) { // [  {  ]
			if (isOverlapping(&(*iter), m_pCurrent)) {
				iter->m_endAddress = m_pCurrent->m_startAddress - 1;
				continue;
			}
			{
				const auto next = std::next(iter);
				iter = _fbsKeepHidden(iter) || _fbsSetAside(iter, m_pCurrent->m_startAddress, m_pCurrent->m_endAddress) ?
					next : m_list.erase(iter);
			}
		} else if (m_pCurrent->m_startAddress <= iter->m_startAddress && m_pCurrent->m_endAddress >= iter->m_startAddress) { // {  [  }
			if (isOverlapping(m_pCurrent, &(*iter))) {
				m_pCurrent->m_endAddress = iter->m_startAddress - 1;
				continue;
			}
			{
				const auto next = std::next(iter);
				iter = _fbsKeepHidden(iter) || _fbsSetAside(iter, m_pCurrent->m_startAddress, m_pCurrent->m_endAddress) ?
					next : m_list.erase(iter);
			}
		}
	} while (iter != m_list.begin());
}

FrameBuffer * FrameBufferList::findTmpBuffer(u32 _address)
{
	for (auto iter = m_list.begin(); iter != m_list.end(); ++iter)
		if (iter->m_startAddress > _address || iter->m_endAddress < _address)
				return &(*iter);
	return nullptr;
}

void FrameBufferList::updateCurrentBufferEndAddress()
{
	if (m_pCurrent == nullptr)
		return;
	m_pCurrent->updateEndAddress();
	removeIntersections();
}

void FrameBufferList::_createScreenSizeBuffer()
{
	if (VI.height == 0)
		return;
	m_list.emplace_front();
	FrameBuffer & buffer = m_list.front();
	buffer.init(VI.width * 2, G_IM_FMT_RGBA, G_IM_SIZ_16b, static_cast<u16>(VI.width), false);
}

void FrameBufferList::saveBuffer(u32 _address, u16 _format, u16 _size, u16 _width, bool _cfb)
{
	if (_width > 640)
		return;

	if (_width == 512 && (config.generalEmulation.hacks & hack_RE2) != 0)
		_width = static_cast<u16>(*REG.VI_WIDTH);

	if (config.frameBufferEmulation.enable == 0) {
		if (!g_fbLight) {
			if (m_list.empty())
				_createScreenSizeBuffer();
			return;
		}
		if (FBLight_ColorImage(_address, _width, _size))
			return;
	}

	if (m_pCurrent != nullptr &&
		config.frameBufferEmulation.copyAuxToRDRAM != 0 &&
		(config.generalEmulation.hacks & hack_Snap) == 0) {
		if (m_pCurrent->isAuxiliary()) {
			FrameBuffer_CopyToRDRAM(m_pCurrent->m_startAddress, true);
			removeBuffer(m_pCurrent->m_startAddress);
		}
	}

	DisplayWindow & wnd = dwnd();
	bool bPrevIsDepth = false;
	const FrameBuffer * pPrevious = m_pCurrent;

	if (m_pCurrent != nullptr) {
		if (m_pCurrent->m_startAddress != _address)
			FBDrawn_Leave(m_pCurrent);
		bPrevIsDepth = m_pCurrent->m_isDepthBuffer;
		m_pCurrent->m_readable = true;
		m_pCurrent->updateEndAddress();

		if (!m_pCurrent->m_isDepthBuffer &&
			!m_pCurrent->m_copiedToRdram &&
			!m_pCurrent->m_cfb &&
			!m_pCurrent->m_cleared &&
			m_pCurrent->m_RdramCopy.empty() &&
			m_pCurrent->m_height > 1) {
			m_pCurrent->copyRdram();
		}

		// RMG-K split mode: when the chip drew it, as an RDRAM page write stamp, for buffers
		// that texture loads may read (gDP.cpp). Depth images too (Pokemon Stadium 2's title keeps
		// textures under a cleared depth image). Main buffers only when texture loads read them
		// lately (Mario Golf redraws its lower screen from an older main buffer).
		// RMG-K byte compare (FBByteCmp.h): the reference takes RDRAM over the box this list drew; the page
		// stamp stays as a second signal for texture loads (a CPU write of the same bytes, Dr. Mario 64)
		FBBc_Refresh(m_pCurrent);
		if (FBSplit_Active() && config.frameBufferEmulation.byteCompareLite == 0 &&
			(FBSplit_TexReadLately(m_pCurrent) || !FBSplit_IsMain(m_pCurrent->m_startAddress, m_pCurrent->m_width, m_pCurrent->m_size)) &&
			(m_pCurrent->m_fbsDrawnStamp == 0 || m_pCurrent->m_fbsStampSerial != FBSplit_CallSerial())) {
			m_pCurrent->m_fbsDrawnStamp = FBSplit_PagesMark(m_pCurrent->m_startAddress, m_pCurrent->m_endAddress);
			m_pCurrent->m_fbsStampSerial = FBSplit_CallSerial();
		}

		removeIntersections();
	}

	const float scaleX = config.frameBufferEmulation.nativeResFactor == 0 ?
		wnd.getScaleX() :
		static_cast<float>(config.frameBufferEmulation.nativeResFactor);

	if (m_pCurrent == nullptr || m_pCurrent->m_startAddress != _address || m_pCurrent->m_width != _width)
		m_pCurrent = findBuffer(_address);

	auto isSubBuffer = [_address, _width, _size, &wnd](const FrameBuffer * _pBuffer) -> bool
	{
		if (_pBuffer->m_swapCount == wnd.getBuffersSwapCount() &&
			!_pBuffer->m_cfb &&
			_pBuffer->m_width == _width &&
			_pBuffer->m_size == _size)
		{
			const u32 stride = _width << _size >> 1;
			const u32 diffFromStart = _address - _pBuffer->m_startAddress;
			if (diffFromStart % stride != 0)
				return true;
			const u32 diffFromEnd = _pBuffer->m_endAddress - _address + 1;
			if ((diffFromEnd / stride > 5))
				return true;
		}
		return false;
	};

	auto isOverlappingBuffer = [_address, _width, _size](const FrameBuffer * _pBuffer) -> bool
	{
		if (_pBuffer->m_width == _width && _pBuffer->m_size == _size) {
			const u32 stride = _width << _size >> 1;
			const u32 diffEnd = _pBuffer->m_endAddress - _address + 1;
			if ((diffEnd / stride < 5))
				return true;
		}
		return false;
	};

	if (m_pCurrent != nullptr) {
		m_pCurrent->m_originX = m_pCurrent->m_originY = 0;
		if ((m_pCurrent->m_startAddress != _address)) {
			if (isSubBuffer(m_pCurrent)) {
				const u32 stride = _width << _size >> 1;
				const u32 addrOffset = _address - m_pCurrent->m_startAddress;
				m_pCurrent->m_originX = (addrOffset % stride) >> (_size - 1);
				m_pCurrent->m_originY = addrOffset / stride;
				gSP.changed |= CHANGED_VIEWPORT;
				gDP.changed |= CHANGED_SCISSOR;
				if (m_pCurrent != pPrevious) {
					// RMG-K: draws would go on into the last colour image
					m_pCurrent->m_resolved = false;
					m_pCurrent->m_copied = false;
					gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, m_pCurrent->m_FBO);
					FBSplit_BeforeDraws(m_pCurrent);
				}
				return;
			} else if (isOverlappingBuffer(m_pCurrent)) {
				m_pCurrent->m_endAddress = _address - 1;
				m_pCurrent = nullptr;
			} else {
				_removeBuffer(m_pCurrent->m_startAddress, true);
				m_pCurrent = nullptr;
			}
		} else if ((m_pCurrent->m_width != _width) ||
					// RMG-K split mode: a buffer whose texture was made for
					// colour holds a larger pixel size as well (as it holds a
					// smaller one below)
					(m_pCurrent->m_size < _size && !(FBSplit_Active() && m_pCurrent->m_fbsAllocSize > G_IM_SIZ_8b)) ||
					// (split mode: another scale is no reason, _fbsFit)
					(m_pCurrent->m_scale != scaleX && !(FBSplit_Active() && config.video.multisampling == 0))) {
			_removeBuffer(m_pCurrent->m_startAddress, true);
			m_pCurrent = nullptr;
		} else {
			_fbsFit(*m_pCurrent);
			m_pCurrent->m_resolved = false;
			gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, m_pCurrent->m_FBO);
			if (m_pCurrent->m_size != _size) {
				FBSplit_BeforeDraws(m_pCurrent);
				f32 fillColor[4];
				gDPGetFillColor(fillColor);
				wnd.getDrawer().clearColorBuffer(fillColor);
				FBDrawn_Forget(m_pCurrent);
				// RMG-K split mode: a buffer kept for a larger pixel size (above) is cleared like a new one and
				// starts with a new one's height, as one made again would; otherwise its end could reach into
				// the next buffer, which removeIntersections would then remove.
				const bool larger = m_pCurrent->m_size < _size;
				m_pCurrent->m_size = _size;
				if (larger) {
					m_pCurrent->m_height = _cfb ? VI.height : 1;
					m_pCurrent->updateEndAddress();
				}
				m_pCurrent->m_pTexture->format = _format;
				m_pCurrent->m_pTexture->size = _size;
				if (m_pCurrent->m_pResolveTexture != nullptr) {
					m_pCurrent->m_pResolveTexture->format = _format;
					m_pCurrent->m_pResolveTexture->size = _size;
				}
				if (m_pCurrent->m_copiedToRdram)
					m_pCurrent->copyRdram();
			}
		}
	}
	// RMG-K split mode: the main buffer a hidden run removed comes back (fbsHiddenRunEnd, FrameBuffer.h), and so does
	// one set aside whose memory still belongs to its picture
	if (m_pCurrent == nullptr && !_cfb && !m_fbsAside.empty()) {
		for (auto it = m_fbsAside.begin(); it != m_fbsAside.end(); ++it) {
			if (it->m_startAddress == _address && it->m_width == _width && it->m_size == _size &&
				(it->m_fbsHiddenKept || (it->m_fbsDrawnOver.empty() && FBBc_UnchangedPercent(&*it) == 100))) {
				_fbsMoveBack(it, m_list.begin());
				m_pCurrent = &m_list.front();
				_fbsFit(*m_pCurrent);
				m_pCurrent->m_resolved = false;
				gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, m_pCurrent->m_FBO);
				break;
			}
		}
	}
	const bool bNew = m_pCurrent == nullptr;
	if  (bNew) {
		// Wasn't found or removed, create a new one
		m_list.emplace_front();
		FrameBuffer & buffer = m_list.front();
		buffer.init(_address, _format, _size, _width, _cfb);
		buffer.m_fbsMadeFrame = FBSplit_RunFrame();
		buffer.m_fbsUsedShown = FBSplit_ShownVi();
		m_pCurrent = &buffer;
		RDRAMtoColorBuffer::get().copyFromRDRAM(m_pCurrent);
		FBBc_Created(m_pCurrent);	// RMG-K byte compare: the reference, as the seed took RDRAM
		if (_cfb)
			m_pCurrent->copyRdram();
	}

	if (_address == gDP.depthImageAddress)
		depthBufferList().saveBuffer(_address);
	else {
		attachDepthBuffer();
		FBSplit_BeforeDraws(m_pCurrent, bNew);
	}

	DebugMsg( DEBUG_NORMAL, "FrameBuffer_SaveBuffer( 0x%08X )\n", _address);

	if (m_pCurrent->isAuxiliary() &&
		m_pCurrent->m_pDepthBuffer != nullptr &&
		bPrevIsDepth &&
		!FBSplit_DepthClearLeftOut() &&
		(config.generalEmulation.hacks&hack_LoadDepthTextures) == 0) {
		// N64 games may use partial depth buffer clear for aux buffers
		// It will not work for GL, so we have to force clear depth buffer for aux buffer
		wnd.getDrawer().clearDepthBuffer();
	}

	if ((config.generalEmulation.hacks & hack_subscreen) != 0u &&
		_format == G_IM_FMT_I && _size == G_IM_SIZ_8b)
		gDP.m_subscreen = gDP.otherMode._u64 == 0x00000cf00f0a0004;

	m_pCurrent->m_isDepthBuffer = _address == gDP.depthImageAddress;
	m_pCurrent->m_isPauseScreen = m_pCurrent->m_isOBScreen = false;
	m_pCurrent->m_copied = false;
	m_pCurrent->m_swapCount = wnd.getBuffersSwapCount();
	const int frame = FBSplit_RunFrame();
	if (frame != m_pCurrent->m_fbsUsedAt) {
		const int since = frame - m_pCurrent->m_fbsUsedAt;
		m_pCurrent->m_fbsUsedIn = since > 0 && since < 32 ? m_pCurrent->m_fbsUsedIn << since : 0;
		m_pCurrent->m_fbsUsedAt = frame;
	}
	m_pCurrent->m_fbsUsedIn |= 1;
}

void FrameBufferList::copyAux()
{
	for (auto iter = m_list.begin(); iter != m_list.end(); ++iter) {
		if (iter->isAuxiliary())
			FrameBuffer_CopyToRDRAM(iter->m_startAddress, true);
	}
}

void FrameBufferList::removeAux()
{
	for (auto iter = m_list.begin(); iter != m_list.end(); ++iter) {
		while (iter->isAuxiliary()) {
			if (&(*iter) == m_pCurrent) {
				m_pCurrent = nullptr;
				gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
			}
			iter = m_list.erase(iter);
			if (iter == m_list.end())
				return;
		}
	}
}

void FrameBufferList::removeBuffer(u32 _address )
{
	_removeBuffer(_address, false);
}

// _setAside: another colour image starts in its memory (fbsFindAside)
void FrameBufferList::_removeBuffer(u32 _address, bool _setAside)
{
	for (auto iter = m_list.begin(); iter != m_list.end(); ++iter)
		if (iter->m_startAddress == _address) {
			if (&(*iter) == m_pCurrent) {
				m_pCurrent = nullptr;
				gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
			}
			if (!_fbsKeepHidden(iter) && !(_setAside && _fbsSetAside(iter)))
				m_list.erase(iter);
			return;
		}
}

static void _unbindTextures(const FrameBuffer & _b);

// RMG-K split mode: a buffer that may be set aside (fbsFindAside, FrameBuffer.h): a list drew its picture, and its
// reference tells what is written over it
static bool _canSetAside(const FrameBuffer & _b)
{
	return FBSplit_Active() && config.frameBufferEmulation.enable != 0 && config.video.multisampling == 0 && !_b.m_cfb &&
		!_b.m_isDepthBuffer && _b.m_fbsLastDrawVi != 0 && FBBc_Has(&_b);
}

// RMG-K split mode: see fbsHiddenRunEnd (FrameBuffer.h). A main colour buffer a hidden run removes goes aside
bool FrameBufferList::_fbsKeepHidden(FrameBuffers::iterator _it)
{
	if (!FBSplit_InHiddenRun() || _it->m_isDepthBuffer || _it->m_cfb ||
		!FBSplit_IsMain(_it->m_startAddress, _it->m_width, _it->m_size))
		return false;
	_fbsMoveAside(_it);
	m_fbsAside.back().m_fbsHiddenKept = true;
	return true;
}

void FrameBufferList::fbsHiddenRunEnd()
{
	// the list ended: a kept buffer nothing took the place of goes back, the others stay aside or go
	for (auto it = m_fbsAside.begin(); it != m_fbsAside.end();) {
		const auto next = std::next(it);
		if (it->m_fbsHiddenKept) {
			it->m_fbsHiddenKept = false;
			bool taken = false;
			for (const FrameBuffer & b : m_list)
				taken = taken || (b.m_startAddress <= it->m_endAddress && b.m_endAddress >= it->m_startAddress);
			if (!taken)
				_fbsMoveBack(it, m_list.end());
			else if (!_canSetAside(*it))
				_fbsDropAside(it);
		}
		it = next;
	}
}

static void _logAside(const char * _what, const FrameBuffer & _b)
{
	if (!FBSplit_LogOn())
		return;
	char line[128];
	const u32 start = _b.m_fbsDrawnOver.empty() ? 0 : _b.m_fbsDrawnOver.back().start;
	const u32 end = _b.m_fbsDrawnOver.empty() ? 0 : _b.m_fbsDrawnOver.back().end;
	std::snprintf(line, sizeof(line), "A %s buf=%06x-%06x w=%u over=%06x-%06x made=%d frame=%d", _what, _b.m_startAddress,
		_b.m_endAddress, _b.m_width, start, end, _b.m_fbsMadeFrame, _b.m_fbsAsideFrame);
	FBSplit_LogText(line);
}

void FrameBufferList::_fbsMoveAside(FrameBuffers::iterator _it)
{
	if (&(*_it) == m_pCurrent)
		m_pCurrent = nullptr;
	if (&(*_it) == m_pCopy)
		m_pCopy = nullptr;
	_it->m_fbsAside = true;
	_it->m_fbsAsideFrame = FBSplit_RunFrame();
	_it->m_fbsUsedShown = FBSplit_ShownVi();
	m_fbsAside.splice(m_fbsAside.end(), m_list, _it);
}

void FrameBufferList::_fbsMoveBack(FrameBuffers::iterator _it, FrameBuffers::iterator _to)
{
	_logAside("back", *_it);
	_it->m_fbsAside = _it->m_fbsHiddenKept = false;
	_it->m_fbsAsideFrame = -1;
	_it->m_fbsDrawnOver.clear();
	_it->m_bcCheckStamp = 0;	// it was left out of the checks (FBBc_DiffAll)
	m_list.splice(_to, m_fbsAside, _it);
}

FrameBufferList::FrameBuffers::iterator FrameBufferList::_fbsDropAside(FrameBuffers::iterator _it)
{
	_logAside("gone", *_it);
	_unbindTextures(*_it);
	gDP.changed |= CHANGED_TMEM;
	return m_fbsAside.erase(_it);
}

void FrameBufferList::_fbsDropAllAside()
{
	while (!m_fbsAside.empty())
		_fbsDropAside(m_fbsAside.begin());
}

// At most, between lists; with very large pictures up to kAsideMost, for four of them
static const size_t kAsideBuffers = 16;
static const u64 kAsideBytes = 96U << 20, kAsideMost = 160U << 20;
static const u32 kUnusedUpdates = 16;		// shown screen updates one stays without being read

// _start, _end: what was drawn over already
bool FrameBufferList::_fbsSetAside(FrameBuffers::iterator _it, u32 _start, u32 _end)
{
	if (!_canSetAside(*_it))
		return false;
	// a list that takes the same memory again and again
	if (m_fbsAside.size() >= 2 * kAsideBuffers)
		_fbsDropAside(m_fbsAside.begin());
	_fbsMoveAside(_it);
	_fbsDrawnOver(m_fbsAside.back(), _start, _end);
	_logAside("aside", m_fbsAside.back());
	return true;
}

// [_start, _end] was drawn over in the frame that runs
void FrameBufferList::_fbsDrawnOver(FrameBuffer & _b, u32 _start, u32 _end)
{
	_start = std::max(_start, _b.m_startAddress);
	_end = std::min(_end, _b.m_endAddress);
	if (_end < _start)
		return;
	auto & over = _b.m_fbsDrawnOver;
	if (!over.empty()) {
		if (over.back().start <= _start && over.back().end >= _end)
			return;
		_start = std::min(_start, over.back().start);
		_end = std::max(_end, over.back().end);
	}
	const int frame = FBSplit_RunFrame();
	while (!over.empty() && over.back().frame >= frame)
		over.pop_back();
	over.push_back({ frame, _start, _end });
}

// a draw into the colour image, one a re-run drops too: the rows it can reach, and those of the depth it writes
void FrameBufferList::_fbsNoteDrawnOver(f32 _minY, f32 _maxY)
{
	const s32 top = static_cast<s32>(floorf(std::max(_minY, std::max(gDP.scissor.uly, 0.0f))));
	const s32 bottom = static_cast<s32>(ceilf(std::min(_maxY, gDP.scissor.lry)));
	if (bottom <= top)
		return;
	const auto note = [&](u32 _address, u32 _stride) {
		for (FrameBuffer & b : m_fbsAside)
			_fbsDrawnOver(b, _address + _stride * top, _address + _stride * bottom - 1);
	};
	const u32 stride = gDP.colorImage.width << gDP.colorImage.size >> 1;
	if (stride != 0)
		note(gDP.colorImage.address, stride);
	if (gDP.otherMode.depthUpdate != 0 && gDP.otherMode.cycleType < G_CYC_COPY && gDP.depthImageAddress != 0 &&
		gDP.depthImageAddress != gDP.colorImage.address && gDP.colorImage.width != 0)
		note(gDP.depthImageAddress, gDP.colorImage.width * 2);
}

FrameBuffer * FrameBufferList::fbsFindAside(u32 _address, u32 _bytes)
{
	if (_bytes == 0 || !FBSplit_Active())
		return nullptr;
	const u32 end = _address + _bytes - 1;
	for (auto it = m_fbsAside.rbegin(); it != m_fbsAside.rend(); ++it) {
		if (it->m_startAddress > _address || it->m_endAddress < end || !FBBc_Has(&*it))
			continue;
		if (!it->m_fbsDrawnOver.empty() && it->m_fbsDrawnOver.back().start <= end && it->m_fbsDrawnOver.back().end >= _address)
			continue;
		return &*it;
	}
	return nullptr;
}

void FrameBufferList::fbsTrimAside(int _oldest)
{
	if (m_fbsAside.empty())
		return;
	const auto bytes = [](const FrameBuffer & _b) {
		return _b.m_pTexture != nullptr ? static_cast<u64>(_b.m_pTexture->width) * _b.m_pTexture->height * 4 : 0; };
	const u32 now = FBSplit_ShownVi();
	u64 total = 0, largest = 0;
	for (auto it = m_fbsAside.begin(); it != m_fbsAside.end();) {
		const auto & over = it->m_fbsDrawnOver;
		const bool whole = !over.empty() && over.back().start <= it->m_startAddress && over.back().end >= it->m_endAddress;
		if (!FBSplit_Active() || now - it->m_fbsUsedShown > kUnusedUpdates ||
			(whole && over.back().frame < _oldest && it->m_fbsAsideFrame < _oldest)) {
			it = _fbsDropAside(it);
			continue;
		}
		total += bytes(*it);
		largest = std::max(largest, bytes(*it));
		++it;
	}
	const u64 most = std::max(kAsideBytes, std::min(4 * largest, kAsideMost));
	while (m_fbsAside.size() > kAsideBuffers || total > most) {
		auto longest = m_fbsAside.begin();
		for (auto it = m_fbsAside.begin(); it != m_fbsAside.end(); ++it)
			if (now - it->m_fbsUsedShown > now - longest->m_fbsUsedShown)
				longest = it;
		total -= bytes(*longest);
		_fbsDropAside(longest);
	}
}

void FrameBufferList::fbsRewindAside(int _frame)
{
	const auto remove = [this](FrameBuffers & _list, FrameBuffers::iterator _it) {
		_logAside("unmade", *_it);
		if (&(*_it) == m_pCurrent) {
			m_pCurrent = nullptr;
			gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
		}
		if (&(*_it) == m_pCopy)
			m_pCopy = nullptr;
		_it->m_bcRef.clear();	// it never was: its RDRAM is no picture's (FBBc_Gone)
		_unbindTextures(*_it);
		gDP.changed |= CHANGED_TMEM;
		return _list.erase(_it);
	};
	for (auto it = m_fbsAside.begin(); it != m_fbsAside.end();) {
		const auto next = std::next(it);
		auto & over = it->m_fbsDrawnOver;
		while (!over.empty() && over.back().frame >= _frame)
			over.pop_back();
		if (it->m_fbsMadeFrame >= _frame)
			remove(m_fbsAside, it);
		else if (it->m_fbsAsideFrame >= _frame) {
			for (auto b = m_list.begin(); b != m_list.end();)
				b = b->m_fbsMadeFrame >= _frame && b->m_startAddress <= it->m_endAddress && b->m_endAddress >= it->m_startAddress ?
					remove(m_list, b) : std::next(b);
			_fbsMoveBack(it, m_list.begin());
		}
		it = next;
	}
}

void FrameBufferList::fbsRewindUses(int _frame)
{
	for (FrameBuffers * pList : { &m_list, &m_fbsAside })
		for (FrameBuffer & b : *pList) {
			if (b.m_fbsUsedAt < _frame)
				continue;
			const u32 back = static_cast<u32>(b.m_fbsUsedAt - _frame) + 1;
			b.m_fbsUsedIn = back < 32 ? b.m_fbsUsedIn >> back : 0;
			b.m_fbsUsedAt = _frame - 1;
			u32 n = 0;
			while (n < 32 && (b.m_fbsUsedIn >> n & 1) == 0)
				++n;
			b.m_swapCount = n < 32 ? FBSplit_SwapsAt(b.m_fbsUsedAt - static_cast<int>(n)) : ~0U;
		}
}

void FrameBufferList::fbsRemoveUnmade(u32 _id)
{
	for (FrameBuffers * pList : { &m_list, &m_fbsAside })
		for (auto it = pList->begin(); it != pList->end(); ++it) {
			if (it->m_lmId != _id)
				continue;
			it->m_bcRef.clear();	// it never was: its RDRAM is no picture's (FBBc_Gone)
			if (&(*it) == m_pCurrent) {
				m_pCurrent = nullptr;
				gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
			}
			_unbindTextures(*it);
			gDP.changed |= CHANGED_TMEM;
			pList->erase(it);
			return;
		}
}

void FrameBufferList::fbsNoteLost(int _frame, bool _stands)
{
	for (FrameBuffers * pList : { &m_list, &m_fbsAside })
		for (FrameBuffer & b : *pList)
			if (b.m_fbsFrame >= _frame) {
				b.m_fbsLost = true;
				b.m_fbsStands = _stands;
				b.m_fbsStandsFrame = b.m_fbsFrame;
				b.m_fbsFrame = b.m_fbsKeptFrame = -1;
			}
	depthBufferList().fbsForgetFrames(_frame);
}

void FrameBufferList::fbsTakeLost()
{
	for (FrameBuffers * pList : { &m_list, &m_fbsAside })
		for (FrameBuffer & b : *pList)
			b.m_fbsLost = b.m_fbsStands = false;
}

void FrameBufferList::fbsNewSession()
{
	fbsTakeLost();
	for (FrameBuffers * list : { &m_list, &m_light, &m_fbsAside })
		for (FrameBuffer & b : *list) {
			b.m_fbsFrame = b.m_fbsStandsFrame = b.m_fbsKeptFrame = b.m_fbsMadeFrame = b.m_fbsAsideFrame = -1;
			if (!b.m_fbsDrawnOver.empty())
				b.m_fbsDrawnOver = { { -1, b.m_fbsDrawnOver.back().start, b.m_fbsDrawnOver.back().end } };
		}
	depthBufferList().fbsForgetFrames(0);
}

bool FrameBufferList::fbsDrewMain(int _frame) const
{
	for (const FrameBuffers * pList : { &m_list, &m_fbsAside })
		for (const FrameBuffer & b : *pList)
			if (b.m_fbsFrame == _frame && FBSplit_IsMain(b.m_startAddress, b.m_width, b.m_size))
				return true;
	return false;
}

// a texture unit still current on a texture of the buffer (a tile drawn again without a new load) goes to the dummy
// before the texture is freed
static void _unbindTextures(const FrameBuffer & _b)
{
	TextureCache & cache = textureCache();
	for (u32 t = 0; t < 2; ++t) {
		const CachedTexture * p = cache.current[t];
		if (p != nullptr && (p == _b.m_pTexture || p == _b.m_pDepthTexture || p == _b.m_pColorBufferTexture ||
			p == _b.m_pResolveTexture || p == _b.m_pSubTexture || p == _b.m_pFrameBufferCopyTexture))
			cache.activateDummyCurrent(t);
	}
}

void FrameBufferList::fbsSizeChanged()
{
	for (FrameBuffer & b : m_fbsAside)
		b.m_fbsOldSize = true;
	for (auto it = m_list.begin(); it != m_list.end();) {
		FrameBuffer & b = *it++;
		b.m_fbsOldSize = true;
		// a depth image holds no picture, and the depth buffer made next would take its size (Perfect Dark)
		if (b.m_isDepthBuffer)
			removeBuffer(b.m_startAddress);
	}
}

// RMG-K split mode: the buffer becomes the colour image: the scale and the rows it would have if it was made now
void FrameBufferList::_fbsFit(FrameBuffer & _buffer)
{
	if (!FBSplit_Active() || config.video.multisampling != 0 || _buffer.m_pTexture == nullptr ||
		// a rollback's re-run does not draw into it: nothing to fit
		(FBSplit_InHiddenRun() && FBSplit_IsMain(_buffer.m_startAddress, _buffer.m_width, _buffer.m_size)))
		return;
	const float scale = _buffer.newScale();
	const u32 rows = VI_GetMaxBufferHeight(static_cast<u16>(_buffer.m_width));
	if (_buffer.m_scale == scale && _buffer.m_pTexture->clampHeight >= rows)
		return;
	_unbindTextures(_buffer);
	_buffer.fbsReleaseExtras();
	_buffer.fbsRescale(scale, rows);
	// the new texture was bound to unit 0
	textureCache().activateDummyCurrent(0);
	gSP.changed |= CHANGED_VIEWPORT;
	gDP.changed |= CHANGED_TMEM | CHANGED_SCISSOR;
}

void FrameBufferList::removeBuffers(u32 _width)
{
	m_pCurrent = nullptr;
	for (auto iter = m_list.begin(); iter != m_list.end(); ++iter) {
		while (iter->m_width == _width) {
			if (&(*iter) == m_pCurrent) {
				m_pCurrent = nullptr;
				gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
			}
			iter = m_list.erase(iter);
			if (iter == m_list.end())
				return;
		}
	}
}

void FrameBufferList::depthBufferCopyRdram()
{
	FrameBuffer * pCurrentDepthBuffer = findBuffer(gDP.depthImageAddress);
	if (pCurrentDepthBuffer != nullptr)
		pCurrentDepthBuffer->copyRdram();
}

void FrameBufferList::fillBufferInfo(void * _pinfo, u32 _size)
{
	FBInfo::FrameBufferInfo* pInfo = reinterpret_cast<FBInfo::FrameBufferInfo*>(_pinfo);

	u32 idx = 0;
	for (auto iter = m_list.begin(); iter != m_list.end(); ++iter) {
		if (iter->m_width == VI.width && !iter->m_cfb && !iter->m_isDepthBuffer) {
			pInfo[idx].addr = iter->m_startAddress;
			pInfo[idx].width = iter->m_width;
			pInfo[idx].height = iter->m_height;
			pInfo[idx++].size = iter->m_size;
			if (idx >= _size)
				return;
		}
	}
}

void FrameBufferList::attachDepthBuffer()
{
	FrameBuffer * pCurrent = config.frameBufferEmulation.enable == 0 ? &m_list.back() : m_pCurrent;
	if (pCurrent == nullptr)
		return;

	DepthBuffer * pDepthBuffer = pCurrent->m_isDepthBuffer ? depthBufferList().findBuffer(pCurrent->m_startAddress) : depthBufferList().getCurrent();

	if (pCurrent->m_FBO.isNotNull() && pDepthBuffer != nullptr) {
		pDepthBuffer->initDepthImageTexture(pCurrent);
		pDepthBuffer->initDepthBufferTexture(pCurrent);

		bool goodDepthBufferTexture = false;
		if (Context::DepthFramebufferTextures) {
			if (Context::WeakBlitFramebuffer)
				goodDepthBufferTexture = pDepthBuffer->m_pDepthBufferTexture->width == pCurrent->m_pTexture->width;
			else
				goodDepthBufferTexture = pDepthBuffer->m_pDepthBufferTexture->width >= pCurrent->m_pTexture->width ||
											std::abs(static_cast<s32>(pCurrent->m_width) - static_cast<s32>(pDepthBuffer->m_width)) < 2;
		} else {
			goodDepthBufferTexture = pDepthBuffer->m_depthRenderbufferWidth == pCurrent->m_pTexture->width;
		}

		if (goodDepthBufferTexture) {
			pCurrent->m_pDepthBuffer = pDepthBuffer;
			pDepthBuffer->setDepthAttachment(pCurrent->m_FBO, bufferTarget::DRAW_FRAMEBUFFER);
			if (config.frameBufferEmulation.N64DepthCompare != Config::dcDisable)
				pDepthBuffer->bindDepthImageTexture(pCurrent->m_FBO);
		} else
			pCurrent->m_pDepthBuffer = nullptr;
	} else
		pCurrent->m_pDepthBuffer = nullptr;

	assert(!gfxContext.isFramebufferError());
}

void FrameBufferList::clearDepthBuffer(DepthBuffer * _pDepthBuffer)
{
	Context::FrameBufferRenderTarget params;
	params.attachment = gfxContext.getFramebufferTextureFormats().depthAttachment;
	params.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
	params.textureTarget = Context::DepthFramebufferTextures ? textureTarget::TEXTURE_2D : textureTarget::RENDERBUFFER;
	bool detached = false;
	for (FrameBuffers * pList : { &m_list, &m_light, &m_fbsAside })
		for (FrameBuffer & b : *pList) {
			if (b.m_pDepthBuffer != _pDepthBuffer)
				continue;
			b.m_pDepthBuffer = nullptr;
			// its memory is freed only once no framebuffer holds it
			params.bufferHandle = b.m_FBO;
			gfxContext.addFrameBufferRenderTarget(params);
			detached = true;
		}
	if (detached)
		setCurrentDrawBuffer();
}

void FrameBuffer_Init()
{
	frameBufferList().init();
	if (config.frameBufferEmulation.enable != 0) {
	ColorBufferToRDRAM::get().init();
	DepthBufferToRDRAM::get().init();
	RDRAMtoColorBuffer::get().init();
	}
}

void FrameBuffer_Destroy()
{
	FBDrawn_Destroy();
	RDRAMtoColorBuffer::get().destroy();
	DepthBufferToRDRAM::get().destroy();
	ColorBufferToRDRAM::get().destroy();
	frameBufferList().destroy();
}

void FrameBufferList::_renderScreenSizeBuffer()
{
	if (m_list.empty())
		return;

	DisplayWindow & wnd = dwnd();
	GraphicsDrawer & drawer = wnd.getDrawer();
	FrameBuffer *pBuffer = &m_list.back();
	PostProcessor & postProcessor = PostProcessor::get();
	FrameBuffer * pFilteredBuffer = pBuffer;
	for (const auto & f : postProcessor.getPostprocessingList())
		pFilteredBuffer = f(postProcessor, pFilteredBuffer);
	CachedTexture * pBufferTexture = pFilteredBuffer->m_pTexture;

	const u32 wndWidth = wnd.getWidth();
	const u32 wndHeight = wnd.getHeight();
	s32 srcCoord[4] = { 0, 0, static_cast<s32>(wndWidth), static_cast<s32>(wndHeight) };

	const u32 screenWidth = wnd.getScreenWidth();
	const u32 screenHeight = wnd.getScreenHeight();
	const u32 wndHeightOffset = wnd.getHeightOffset();
	const s32 hOffset = (screenWidth - wndWidth) / 2;
	const s32 vOffset = (screenHeight - wndHeight) / 2 + wndHeightOffset;
	s32 dstCoord[4] = { hOffset, vOffset, hOffset + static_cast<s32>(wndWidth), vOffset + static_cast<s32>(wndHeight) };

	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);

	gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);

	GraphicsDrawer::BlitOrCopyRectParams blitParams;
	blitParams.srcX0 = srcCoord[0];
	blitParams.srcY0 = srcCoord[3];
	blitParams.srcX1 = srcCoord[2];
	blitParams.srcY1 = srcCoord[1];
	blitParams.srcWidth = wndWidth;
	blitParams.srcHeight = wndHeight;
	blitParams.dstX0 = dstCoord[0];
	blitParams.dstY0 = dstCoord[1];
	blitParams.dstX1 = dstCoord[2];
	blitParams.dstY1 = dstCoord[3];
	blitParams.dstWidth = screenWidth;
	blitParams.dstHeight = screenHeight + wndHeightOffset;
	const bool downscale = blitParams.srcWidth >= blitParams.dstWidth || blitParams.srcHeight >= blitParams.dstHeight;
	blitParams.filter = downscale || config.generalEmulation.enableHybridFilter > 0 ?
		textureParameters::FILTER_LINEAR :
		textureParameters::FILTER_NEAREST; //upscale; hybridFilter disabled
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.tex[0] = pBufferTexture;
	blitParams.combiner = downscale ? CombinerInfo::get().getTexrectDownscaleCopyProgram() :
		CombinerInfo::get().getTexrectUpscaleCopyProgram();
	blitParams.readBuffer = pFilteredBuffer->m_FBO;
	blitParams.drawBuffer = ObjectHandle::defaultFramebuffer;

	drawer.blitOrCopyTexturedRect(blitParams);

	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);

	wnd.swapBuffers();
	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, pBuffer->m_FBO);
	if (config.frameBufferEmulation.forceDepthBufferClear != 0) {
		drawer.clearDepthBuffer();
	}
	gDP.changed |= CHANGED_SCISSOR;
}

void FrameBufferList::RdpUpdate::init()
{
	oldvstart = 0U;
	prevvicurrent = 0U;
	prevwasblank = false;
	prevserrate = false;
	oldlowerfield = false;
	emucontrolsvicurrent = -1;
}

/* This function was taken from angrylion's code and adopted for my needs */
bool FrameBufferList::RdpUpdate::update(RdpUpdateResult & _result)
{
	static const s32 PRESCALE_WIDTH = 640U;
	static const s32 PRESCALE_HEIGHT = 625U;

	const s32 x_add = _SHIFTR(*REG.VI_X_SCALE, 0, 12);
	const s32 y_add = _SHIFTR(*REG.VI_Y_SCALE, 0, 12);
	const u32 v_sync = _SHIFTR(*REG.VI_V_SYNC, 0, 10);
	const bool ispal = (v_sync > 550);
	const s32 x1 = _SHIFTR( *REG.VI_H_START, 16, 10 );
	const s32 y1 = _SHIFTR( *REG.VI_V_START, 16, 10 );
	const s32 x2 = _SHIFTR( *REG.VI_H_START, 0, 10 );
	s32 y2 = _SHIFTR( *REG.VI_V_START, 0, 10 );
	if (y2 < y1)
		y2 = ispal ? 44 + 576 : 34 + 480;

	const s32 delta_x = x2 - x1;
	const s32 delta_y = y2 - y1;
	const u32 vitype = _SHIFTR( *REG.VI_STATUS, 0, 2 );

	const bool serration_pulses = (*REG.VI_STATUS & VI_STATUS_SERRATE_ENABLED) != 0;
	const bool validinterlace = ((vitype & 2) != 0 ) && serration_pulses;
	if (validinterlace && prevserrate && emucontrolsvicurrent < 0)
		emucontrolsvicurrent = (*REG.VI_V_CURRENT_LINE & 1) != prevvicurrent ? 1 : 0;

	bool lowerfield = 0;
	if (validinterlace) {
		if (emucontrolsvicurrent == 1)
			lowerfield = (*REG.VI_V_CURRENT_LINE & 1) == 0;
		else if (!emucontrolsvicurrent) {
			if (y1 == oldvstart)
				lowerfield = !oldlowerfield;
			else
				lowerfield = y1 < oldvstart;
		}
	}

	oldlowerfield = lowerfield;

	if (validinterlace) {
		prevserrate = true;
		prevvicurrent = *REG.VI_V_CURRENT_LINE & 1;
		oldvstart = y1;
	} else
		prevserrate = false;

	s32 hres = delta_x;
	s32 vres = delta_y;
	s32 h_start = x1 - (ispal ? 128 : 108);
	s32 v_start = (y1 - (ispal ? 44 : 34)) / 2;
	s32 x_start = _SHIFTR(*REG.VI_X_SCALE, 16, 12);
	s32 y_start = _SHIFTR(*REG.VI_Y_SCALE, 16, 12);

	bool h_start_clamped = h_start < 0;
	if (h_start < 0) {
		x_start -= x_add * h_start;
		hres += h_start;

		h_start = 0;
	}

	if (v_start < 0) {
		y_start += (y_add * (-v_start));
		v_start = 0;
	}

	vres >>= 1;

	const bool hres_clamped = hres + h_start > PRESCALE_WIDTH;
	if (hres_clamped)
		hres = PRESCALE_WIDTH - h_start;
	if (vres + v_start > PRESCALE_HEIGHT)
		vres = PRESCALE_HEIGHT - v_start;

	s32 vactivelines = static_cast<s32>(v_sync - (ispal ? 44 : 34));
	if (vactivelines > PRESCALE_HEIGHT) {
		LOG(LOG_VERBOSE, "VI_V_SYNC_REG too big");
		return false;
	}

	if (vactivelines < 0) {
		LOG(LOG_VERBOSE, "vactivelines lesser than 0");
		return false;
	}

	if (hres <= 0 || vres <= 0 || ((vitype & 2) == 0 && prevwasblank)) /* early return. */
		return false;

	if ((vitype & 2) == 0) {
		prevwasblank = true;
		return false;
	}

	prevwasblank = false;

	_result.vi_hres = static_cast<u32>(hres);
	_result.vi_vres = static_cast<u32>(vres);
	_result.vi_ispal = ispal;
	_result.vi_h_start = static_cast<u32>(h_start);
	_result.vi_v_start = static_cast<u32>(v_start);
	_result.vi_x_start = static_cast<u32>(x_start);
	_result.vi_y_start = static_cast<u32>(y_start);
	_result.vi_x_add = static_cast<u32>(x_add);
	_result.vi_y_add = static_cast<u32>(y_add);
	_result.vi_minhpass = h_start_clamped ? 0 : 8;
	_result.vi_maxhpass = hres_clamped ? 0 : 7;
	_result.vi_width = _SHIFTR(*REG.VI_WIDTH, 0, 12);
	_result.vi_lowerfield = lowerfield;
	_result.vi_origin = _SHIFTR(*REG.VI_ORIGIN, 0, 24);
	_result.vi_fsaa = (*REG.VI_STATUS & 512) == 0;
	_result.vi_divot = (*REG.VI_STATUS & VI_STATUS_DIVOT_ENABLED) != 0;
	return true;

#if 0
	{
		int pixels;
		int prevy, y_start;
		int cur_x, line_x;
		register int i;
		const int VI_width = *GET_GFX_INFO(VI_WIDTH) & 0x00000FFF;
		const int x_add = *GET_GFX_INFO(VI_X_SCALE) & 0x00000FFF;
		const int y_add = *GET_GFX_INFO(VI_Y_SCALE) & 0x00000FFF;

		y_start = *GET_GFX_INFO(VI_Y_SCALE) >> 16 & 0x0FFF;

		//while (--vres >= 0)
		{
			x_start = *GET_GFX_INFO(VI_X_SCALE) >> 16 & 0x0FFF;
			prescale_ptr += line_count;

			prevy = y_start >> 10;
			pixels = VI_width * prevy;

			//for (i = 0; i < hres; i++)
			{
				unsigned long pix;
				unsigned long addr;

				line_x = x_start >> 10;
				cur_x = pixels + line_x;

				x_start += x_add;
				addr = frame_buffer + 4 * cur_x;
				pix = *(int32_t *)(RDRAM + addr);
			}
			y_start += y_add;
		}
	}
#endif
}

s32 FrameBufferList::OverscanBuffer::getHOffset() const
{
	if (m_enabled)
		return 0;

	return m_hOffset;
}

s32 FrameBufferList::OverscanBuffer::getVOffset() const
{
	if (m_enabled)
		return 0;

	return m_vOffset;
}

f32 FrameBufferList::OverscanBuffer::getScaleX() const
{
	if (m_enabled)
		return m_scale;
	return dwnd().getScaleX();
}

f32 FrameBufferList::OverscanBuffer::getScaleY(u32 _fullHeight) const
{
	if (m_enabled)
		return m_scale;

	return static_cast<f32>(dwnd().getHeight()) / static_cast<f32>(_fullHeight);
}

void FrameBufferList::OverscanBuffer::init()
{
	m_enabled = config.frameBufferEmulation.enableOverscan != 0;
	if (m_enabled)
		m_FBO = gfxContext.createFramebuffer();

	DisplayWindow & wnd = dwnd();
	m_hOffset = (wnd.getScreenWidth() - wnd.getWidth()) / 2;
	m_vOffset = (wnd.getScreenHeight() - wnd.getHeight()) / 2;
	m_scale = wnd.getScaleX();
	m_drawingWidth = wnd.getWidth();
	m_bufferWidth = wnd.getScreenWidth();
	m_bufferHeight = wnd.getScreenHeight() + wnd.getHeightOffset();
}

void FrameBufferList::OverscanBuffer::destroy()
{
	gfxContext.deleteFramebuffer(m_FBO);
	m_FBO = graphics::ObjectHandle::null;
	textureCache().removeFrameBufferTexture(m_pTexture);
	m_pTexture = nullptr;
	textureCache().removeFrameBufferTexture(m_pDepthTexture);
	m_pDepthTexture = nullptr;
#if defined(OS_WINDOWS)
	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	gfxContext.clearDepthBuffer();
#endif
}

void FrameBufferList::OverscanBuffer::setInputBuffer(const FrameBuffer *  _pBuffer)
{
	if (!m_enabled) {
		return;
	}

	if (m_pTexture != nullptr &&
		m_pTexture->width == _pBuffer->m_pTexture->width &&
		m_pTexture->height == _pBuffer->m_pTexture->height &&
		m_scale == _pBuffer->m_scale) {
		return;
	}

	textureCache().removeFrameBufferTexture(m_pTexture);
	m_pTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
	const CachedTexture * pSrcTexture = _pBuffer->m_pTexture;
	_initFrameBufferTexture(0,
		_pBuffer->m_width,
		VI_GetMaxBufferHeight(_pBuffer->m_width),
		_pBuffer->m_scale,
		pSrcTexture->format,
		pSrcTexture->size,
		m_pTexture);
	_setAndAttachBufferTexture(m_FBO, m_pTexture, 0, false);
	m_scale = _pBuffer->m_scale;
	m_drawingWidth = m_bufferWidth = m_pTexture->width;
	m_bufferHeight = m_pTexture->height;

	if (config.frameBufferEmulation.copyDepthToMainDepthBuffer == 0)
		return;

	// Init depth texture
	textureCache().removeFrameBufferTexture(m_pDepthTexture);
	m_pDepthTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
	DepthBuffer::_initDepthBufferTexture(_pBuffer, m_pDepthTexture, false);
	Context::FrameBufferRenderTarget params;
	params.attachment = bufferAttachment::DEPTH_ATTACHMENT;
	params.bufferHandle = m_FBO;
	params.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
	params.textureHandle = m_pDepthTexture->name;
	params.textureTarget = textureTarget::TEXTURE_2D;
	gfxContext.addFrameBufferRenderTarget(params);
}

void FrameBufferList::OverscanBuffer::activate()
{
	if (!m_enabled) {
		gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
		return;
	}

	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, m_FBO);
}

void FrameBufferList::OverscanBuffer::draw(u32 _fullHeight, bool _PAL)
{
	if (!m_enabled)
		return;

	DisplayWindow & wnd = dwnd();
	GraphicsDrawer & drawer = wnd.getDrawer();

	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
#if defined(OS_WINDOWS)
	gfxContext.clearDepthBuffer();
#endif
	GraphicsDrawer::BlitOrCopyRectParams blitParams;
	const auto & overscan = _PAL ? config.frameBufferEmulation.overscanPAL : config.frameBufferEmulation.overscanNTSC;
	const s32 left = static_cast<s32>(overscan.left * m_scale);
	const s32 right = static_cast<s32>(overscan.right * m_scale);
	const s32 top = static_cast<s32>(overscan.top * m_scale);
	const s32 bottom = static_cast<s32>(overscan.bottom * m_scale);
	blitParams.srcX0 = left;
	blitParams.srcY0 = static_cast<s32>(_fullHeight * m_scale) - bottom;
	blitParams.srcX1 = static_cast<s32>(m_bufferWidth) - right;
	blitParams.srcY1 = top;
	blitParams.srcWidth = m_pTexture->width;
	blitParams.srcHeight = m_pTexture->height;
	blitParams.dstX0 = m_hOffset;
	blitParams.dstY0 = m_vOffset + static_cast<s32>(wnd.getHeightOffset());
	blitParams.dstX1 = m_hOffset + static_cast<s32>(wnd.getWidth());
	blitParams.dstY1 = m_vOffset + static_cast<s32>(wnd.getHeight() + wnd.getHeightOffset());
	blitParams.dstWidth = wnd.getScreenWidth();
	blitParams.dstHeight = wnd.getScreenHeight() + wnd.getHeightOffset();
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.tex[0] = m_pTexture;
	const bool downscale = blitParams.srcWidth >= blitParams.dstWidth || blitParams.srcHeight >= blitParams.dstHeight;
	blitParams.filter = downscale || config.generalEmulation.enableHybridFilter > 0 ?
		textureParameters::FILTER_LINEAR :
		textureParameters::FILTER_NEAREST; //upscale; hybridFilter disabled
	if (config.frameBufferEmulation.copyDepthToMainDepthBuffer != 0) {
		blitParams.tex[1] = m_pDepthTexture;
		blitParams.combiner = downscale ? CombinerInfo::get().getTexrectColorAndDepthDownscaleCopyProgram() :
			CombinerInfo::get().getTexrectColorAndDepthUpscaleCopyProgram();
	}
	if (blitParams.combiner == nullptr) {
		// copyDepthToMainDepthBuffer not set or not supported
		blitParams.combiner = downscale ? CombinerInfo::get().getTexrectDownscaleCopyProgram() :
			CombinerInfo::get().getTexrectUpscaleCopyProgram();
	}

	blitParams.readBuffer = m_FBO;
	blitParams.invertY = false;

	gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);
//	drawer.blitOrCopyTexturedRect(blitParams);
	drawer.copyTexturedRect(blitParams);
}

void FrameBufferList::renderBuffer(u32 _origin)
{
	if (g_debugger.isDebugMode()) {
		g_debugger.draw();
		return;
	}

	if (config.frameBufferEmulation.enable == 0 && !g_fbLight) {
		_renderScreenSizeBuffer();
		return;
	}

	RdpUpdateResult rdpRes;
	u32 viXScaleReg = *REG.VI_X_SCALE;
	u32 viHStartReg = *REG.VI_H_START;
	// a game can set the line width to 0 while it changes the video mode: no picture either
	if (!m_rdpUpdate.update(rdpRes) || rdpRes.vi_width == 0) {
		// RMG-K split mode: the VI shows no picture (video off), but since then a list finished
		// one (early presentation chose it, _origin): show it with the last VI geometry that had
		// a picture, as frame buffer emulation off would. One from before the video went off
		// goes with it.
		const FrameBuffer * pNew = _origin != 0 && (FBSplit_Active() || g_fbLight) && m_fbsLastRdp.valid ?
			findBuffer(_origin) : nullptr;
		if (pNew != nullptr && (g_fbLight || (pNew->m_fbsFrame >= 0 && m_fbsLastRdp.frame >= 0 ?
			pNew->m_fbsFrame > m_fbsLastRdp.frame : pNew->m_fbsLastDrawVi > m_fbsLastRdp.vi))) {
			rdpRes = m_fbsLastRdp.res;
			viXScaleReg = m_fbsLastRdp.xScale;
			viHStartReg = m_fbsLastRdp.hStart;
		} else {
			gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
			gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);
			dwnd().swapBuffers();
			if (m_pCurrent != nullptr)
				gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, m_pCurrent->m_FBO);
			return;
		}
	} else if (FBSplit_Active() || g_fbLight) {
		m_fbsLastRdp.res = rdpRes;
		m_fbsLastRdp.xScale = viXScaleReg;
		m_fbsLastRdp.hStart = viHStartReg;
		m_fbsLastRdp.vi = FBSplit_Vi();
		m_fbsLastRdp.frame = FBSplit_RunFrame();
		m_fbsLastRdp.valid = true;
	}

	if (_origin != 0)
		rdpRes.vi_origin = _origin;
	FrameBuffer *pBuffer = findBuffer(rdpRes.vi_origin);
	if (pBuffer == nullptr)
		return;
	pBuffer->m_isMainBuffer = true;
	m_fbsLastShown = pBuffer->m_startAddress;
	pBuffer->m_fbsUsedShown = FBSplit_ShownVi();
	m_overscan.setInputBuffer(pBuffer);

	DisplayWindow & wnd = dwnd();
	GraphicsDrawer & drawer = wnd.getDrawer();
	s32 srcY0, srcY1;
	s32 dstX0, dstX1, dstY0, dstY1;
	s32 srcWidth, srcHeight;
	s32 XoffsetLeft = 0, XoffsetRight = 0;
	s32 srcPartHeight = 0;
	s32 dstPartHeight = 0;

	dstY0 = static_cast<s32>(rdpRes.vi_v_start);

	const u32 vFullHeight = rdpRes.vi_ispal ? 288 : 240;
	const f32 dstScaleY = m_overscan.getScaleY(vFullHeight);

	const u32 addrOffset = ((rdpRes.vi_origin - pBuffer->m_startAddress) << 1 >> pBuffer->m_size);
	srcY0 = static_cast<s32>(addrOffset / pBuffer->m_width);
	if ((addrOffset != 0) && (pBuffer->m_width == addrOffset * 2))
		srcY0 = 1;

	if ((rdpRes.vi_width != addrOffset * 2) && (addrOffset % rdpRes.vi_width != 0))
		XoffsetRight = static_cast<s32>(rdpRes.vi_width - addrOffset % rdpRes.vi_width);
	if (XoffsetRight == static_cast<s32>(pBuffer->m_width)) {
		XoffsetRight = 0;
	} else if (XoffsetRight > static_cast<s32>(pBuffer->m_width / 2)) {
		XoffsetRight = 0;
		XoffsetLeft = static_cast<s32>(addrOffset % rdpRes.vi_width);
	}

	if (!rdpRes.vi_lowerfield) {
		const bool lineAbove = srcY0 > 0 && (pBuffer->m_width > 320 || pBuffer->m_height > 240);
		if (lineAbove)
			--srcY0;
		// RMG-K split mode: up a line only together with the source, so each line of the buffer
		// lands on its own line of the screen
		if (dstY0 > 0 && (lineAbove || !(FBSplit_Active() || g_fbLight)))
			--dstY0;
	}

	if ((config.generalEmulation.hacks & hack_LodeRunner) != 0) {
		srcY0 = 1;
		XoffsetRight = XoffsetLeft = 0;
	}

	srcWidth = static_cast<s32>(min(rdpRes.vi_width, (rdpRes.vi_hres * rdpRes.vi_x_add) >> 10));
	srcHeight = static_cast<s32>(rdpRes.vi_width * ((rdpRes.vi_vres*rdpRes.vi_y_add + rdpRes.vi_y_start) >> 10) / pBuffer->m_width);

	const u32 stride = pBuffer->m_width << pBuffer->m_size >> 1;
	FrameBuffer *pNextBuffer = findBuffer(rdpRes.vi_origin + stride * min(u32(srcHeight) - 1, pBuffer->m_height - 1) - 1);
	if (pNextBuffer == pBuffer)
		pNextBuffer = nullptr;

	if (pNextBuffer != nullptr) {
		dstPartHeight = srcY0;
		srcPartHeight = srcY0;
		srcY1 = srcHeight;
		dstY1 = dstY0 + static_cast<s32>(rdpRes.vi_vres) - dstPartHeight;
	} else {
		dstY1 = dstY0 + static_cast<s32>(rdpRes.vi_vres);
		srcY1 = srcY0 + srcHeight;
	}
	PostProcessor & postProcessor = PostProcessor::get();
	FrameBuffer * pFilteredBuffer = pBuffer;
	for (const auto & f : postProcessor.getPostprocessingList())
		pFilteredBuffer = f(postProcessor, pFilteredBuffer);

	const f32 viScaleX = _FIXED2FLOAT(_SHIFTR(viXScaleReg, 0, 12), 10);
	const f32 srcScaleX = pFilteredBuffer->m_scale;
	const f32 dstScaleX = m_overscan.getDrawingWidth() / (640 * viScaleX);
	const s32 hx0 = static_cast<s32>(rdpRes.vi_h_start + rdpRes.vi_minhpass);
	const s32 h0 = (rdpRes.vi_ispal ? 128 : 108);
	const s32 hEnd = _SHIFTR(viHStartReg, 0, 10);
	const s32 hx1 = max(0, h0 + 640 - hEnd + static_cast<s32>(rdpRes.vi_maxhpass));
	//const s32 hx1 = hx0 + rdpRes.vi_hres;
	dstX0 = static_cast<s32>((hx0 * viScaleX + f32(XoffsetRight)) * dstScaleX);
	dstX1 = static_cast<s32>(m_overscan.getDrawingWidth()) - static_cast<s32>(hx1 * viScaleX * dstScaleX);

	const f32 srcScaleY = pFilteredBuffer->m_scale;
	CachedTexture * pBufferTexture = pFilteredBuffer->m_pTexture;
	const s32 cutleft = static_cast<s32>(rdpRes.vi_minhpass * viScaleX * srcScaleX);
	const s32 cutright = static_cast<s32>(rdpRes.vi_maxhpass * viScaleX * srcScaleX);
	s32 srcCoord[4] = { static_cast<s32>((XoffsetLeft) * srcScaleX) + cutleft,
						static_cast<s32>(srcY0*srcScaleY),
						static_cast<s32>((srcWidth + XoffsetLeft - XoffsetRight) * srcScaleX) - cutright,
						min(static_cast<s32>(srcY1*srcScaleY), static_cast<s32>(pBufferTexture->height)) };
	if (srcCoord[2] > pBufferTexture->width || srcCoord[3] > pBufferTexture->height) {
		// RMG-K split mode: an origin early presentation chose that does not fit the buffer
		// the lists drew: the VI origin is shown as without it, and the drawn buffer stays
		if (g_fbLight)
			FBLight_Wake("fit");
		if (_origin != 0 && FBSplit_Active()) {
			FBSplit_EarlyFellBack(*REG.VI_ORIGIN);
			renderBuffer(0);
			return;
		}
		removeBuffer(pBuffer->m_startAddress);
		return;
	}

	const s32 hOffset = m_overscan.getHOffset();
	const s32 vOffset = m_overscan.getVOffset();
	s32 dstCoord[4] = { dstX0 + hOffset,
						vOffset + static_cast<s32>(dstY0*dstScaleY),
						hOffset + dstX1,
						vOffset + static_cast<s32>(dstY1*dstScaleY) };

	ObjectHandle readBuffer;

	if (pFilteredBuffer->m_pTexture->frameBufferTexture == CachedTexture::fbMultiSample) {
		pFilteredBuffer->resolveMultisampledTexture(true);
		readBuffer = pFilteredBuffer->m_resolveFBO;
		pBufferTexture = pFilteredBuffer->m_pResolveTexture;
	} else {
		readBuffer = pFilteredBuffer->m_FBO;
	}

	m_overscan.activate();
	gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);
#if defined(OS_WINDOWS)
	gfxContext.clearDepthBuffer();
#endif

	GraphicsDrawer::BlitOrCopyRectParams blitParams;
	blitParams.srcX0 = srcCoord[0];
	blitParams.srcY0 = srcCoord[1];
	blitParams.srcX1 = srcCoord[2];
	blitParams.srcY1 = srcCoord[3];
	blitParams.srcWidth = pBufferTexture->width;
	blitParams.srcHeight = pBufferTexture->height;
	blitParams.dstX0 = dstCoord[0];
	blitParams.dstY0 = dstCoord[1];
	blitParams.dstX1 = dstCoord[2];
	blitParams.dstY1 = dstCoord[3];
	blitParams.dstWidth = m_overscan.getBufferWidth();
	blitParams.dstHeight = m_overscan.getBufferHeight();
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.tex[0] = pBufferTexture;
	const bool downscale = blitParams.srcWidth >= blitParams.dstWidth || blitParams.srcHeight >= blitParams.dstHeight;
	blitParams.filter = downscale || config.generalEmulation.enableHybridFilter > 0 ?
		textureParameters::FILTER_LINEAR :
		textureParameters::FILTER_NEAREST; //upscale; hybridFilter disabled
	if (config.frameBufferEmulation.copyDepthToMainDepthBuffer != 0) {
		blitParams.tex[1] = pBuffer->m_pDepthTexture;
		blitParams.combiner = downscale ? CombinerInfo::get().getTexrectColorAndDepthDownscaleCopyProgram() :
			CombinerInfo::get().getTexrectColorAndDepthUpscaleCopyProgram();
	}
	if (blitParams.combiner == nullptr) {
		// copyDepthToMainDepthBuffer not set or not supported
		blitParams.combiner = downscale ? CombinerInfo::get().getTexrectDownscaleCopyProgram() :
			CombinerInfo::get().getTexrectUpscaleCopyProgram();
	}
	blitParams.readBuffer = readBuffer;
	blitParams.invertY = config.frameBufferEmulation.enableOverscan == 0;

	drawer.copyTexturedRect(blitParams);

	if (pNextBuffer != nullptr) {
		pNextBuffer->m_isMainBuffer = true;
		pFilteredBuffer = pNextBuffer;
		for (const auto & f : postProcessor.getPostprocessingList())
			pFilteredBuffer = f(postProcessor, pFilteredBuffer);
		srcY1 = srcPartHeight;
		dstY0 = dstY1;
		dstY1 = dstY0 + dstPartHeight;
		if (pFilteredBuffer->m_pTexture->frameBufferTexture == CachedTexture::fbMultiSample) {
			pFilteredBuffer->resolveMultisampledTexture();
			readBuffer = pFilteredBuffer->m_resolveFBO;
			pBufferTexture = pFilteredBuffer->m_pResolveTexture;
		} else {
			readBuffer = pFilteredBuffer->m_FBO;
			pBufferTexture = pFilteredBuffer->m_pTexture;
		}

		blitParams.srcY0 = 0;
		blitParams.srcY1 = min(static_cast<s32>(srcY1*srcScaleY), static_cast<s32>(pFilteredBuffer->m_pTexture->height));
		blitParams.srcWidth = pBufferTexture->width;
		blitParams.srcHeight = pBufferTexture->height;
		blitParams.dstY0 = vOffset + static_cast<s32>(dstY0*dstScaleY);
		blitParams.dstY1 = vOffset + static_cast<s32>(dstY1*dstScaleY);
		blitParams.dstWidth = m_overscan.getBufferWidth();
		blitParams.dstHeight = m_overscan.getBufferHeight();
		blitParams.tex[0] = pBufferTexture;
		blitParams.tex[1] = pNextBuffer->m_pDepthTexture;
		blitParams.mask = blitMask::COLOR_BUFFER;
		blitParams.readBuffer = readBuffer;

		drawer.copyTexturedRect(blitParams);
	}

	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	m_overscan.draw(vFullHeight, rdpRes.vi_ispal);

	wnd.swapBuffers();
	if (m_pCurrent != nullptr) {
		gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, m_pCurrent->m_FBO);
	}
	if (config.frameBufferEmulation.forceDepthBufferClear != 0) {
		drawer.clearDepthBuffer();
	}

	const s32 X = hOffset;
	const s32 Y = static_cast<s32>(wnd.getHeightOffset());
	const s32 W = static_cast<s32>(wnd.getWidth());
	const s32 H = static_cast<s32>(wnd.getHeight());

	gfxContext.setScissor(X, Y, W, H);
	gDP.changed |= CHANGED_SCISSOR;
}

namespace {
// RMG-K window change: the buffers taken out of the list while the rebuild runs (fbsHoldBuffers), with their
// textures held in the texture cache (TextureCache::holdFrameBufferTexture) and their FBOs. Empty otherwise.
std::list<FrameBuffer> s_fbsHeld;
}

void FrameBuffer::fbsReleaseExtras()
{
	// the textures a buffer makes when it needs them: the rebuild frees every cached texture, and these
	// pointers would be left to it. The buffer makes them again (_initSubTexture, _initCopyTexture,
	// copyDepthTexture, getColorFbTexture)
	textureCache().removeFrameBufferTexture(m_pSubTexture);
	m_pSubTexture = nullptr;
	gfxContext.deleteFramebuffer(m_SubFBO);
	m_SubFBO.reset();
	textureCache().removeFrameBufferTexture(m_pFrameBufferCopyTexture);
	m_pFrameBufferCopyTexture = nullptr;
	if (m_copyFBO != ObjectHandle::defaultFramebuffer)
		gfxContext.deleteFramebuffer(m_copyFBO);
	m_copyFBO = ObjectHandle::defaultFramebuffer;
	m_copied = false;
	textureCache().removeFrameBufferTexture(m_pDepthTexture);
	m_pDepthTexture = nullptr;
	_destroyColorFBTexure();
	// depth buffers are made again; the buffer attaches one at its next draw
	m_pDepthBuffer = nullptr;
}

void FrameBuffer::fbsRescale(float _scale, u32 _rows)
{
	FBDrawn_Forget(this);
	CachedTexture * pOld = m_pTexture;
	if (pOld == nullptr || pOld->width == 0 || pOld->height == 0 || (_scale == m_scale && _rows <= pOld->clampHeight))
		return;
	// the size the texture was made for: its storage format (a 16-bit texture may hold an 8-bit image)
	const u16 pixelSize = static_cast<u16>(pOld->size);
	m_scale = _scale;
	CachedTexture * pNew = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
	_initTexture(static_cast<u16>(pOld->clampWidth), static_cast<u16>(std::max<u32>(pOld->clampHeight, _rows)), static_cast<u16>(pOld->format),
		static_cast<u16>(m_fbsAllocSize != 0 ? m_fbsAllocSize : pixelSize), pNew);
	ObjectHandle fbo = gfxContext.createFramebuffer();
	_setAndAttachTexture(fbo, pNew, 0, false);
	if (pNew->clampHeight != pOld->clampHeight)
		gfxContext.clearColorBuffer(0.0f, 0.0f, 0.0f, 0.0f);
	pNew->size = pixelSize;
	GraphicsDrawer::BlitOrCopyRectParams blitParams;
	blitParams.srcX0 = 0;
	blitParams.srcY0 = 0;
	blitParams.srcX1 = pOld->width;
	blitParams.srcY1 = pOld->height;
	blitParams.srcWidth = pOld->width;
	blitParams.srcHeight = pOld->height;
	blitParams.dstX0 = 0;
	blitParams.dstY0 = 0;
	blitParams.dstX1 = pNew->width;
	blitParams.dstY1 = static_cast<s32>(static_cast<f32>(pOld->clampHeight) * _scale);
	blitParams.dstWidth = pNew->width;
	blitParams.dstHeight = pNew->height;
	blitParams.filter = textureParameters::FILTER_LINEAR;
	blitParams.tex[0] = pOld;
	blitParams.combiner = CombinerInfo::get().getTexrectUpscaleCopyProgram();
	blitParams.readBuffer = m_FBO;
	blitParams.drawBuffer = fbo;
	blitParams.mask = blitMask::COLOR_BUFFER;
	dwnd().getDrawer().blitOrCopyTexturedRect(blitParams);
	gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	gfxContext.deleteFramebuffer(m_FBO);
	m_FBO = fbo;
	textureCache().removeFrameBufferTexture(pOld);
	m_pTexture = pNew;
}

bool FrameBufferList::lightEnter(u32 _address, u32 (& _pages)[64])
{
	FrameBuffer * pNewest = _address != 0 ? getBuffer(_address) : nullptr;
	const auto isMain = [](const FrameBuffer & _b) {
		return !_b.m_isDepthBuffer && FBSplit_IsMain(_b.m_startAddress, _b.m_width, _b.m_size);
	};
	if (pNewest == nullptr || !isMain(*pNewest) || pNewest->m_cfb || pNewest->m_pTexture == nullptr ||
		pNewest->m_pDepthBuffer == nullptr || pNewest->m_fbsLastDraw == 0 || FBSplit_InHiddenRun())
		return false;
	_fbsDropAllAside();
	memset(_pages, 0, sizeof(_pages));
	for (auto it = m_list.begin(); it != m_list.end();) {
		const auto next = std::next(it);
		FrameBuffer & b = *it;
		// as in a window change (fbsHoldBuffers): what the game wrote over is no picture any more
		if (&b != pNewest && (b.m_cfb || (!isMain(b) && !b.m_isDepthBuffer &&
			(b.m_fbsLastDrawVi == 0 || (FBBc_Has(&b) && FBBc_UnchangedPercent(&b) < 50))))) {
			m_list.erase(it);
		} else {
			const u32 last = std::min(b.m_endAddress >> 12, 2047u);
			for (u32 page = b.m_startAddress >> 12; page <= last; ++page)
				_pages[page >> 5] |= 1U << (page & 31);
			if (&b != pNewest)
				m_light.splice(m_light.end(), m_list, it);
		}
		it = next;
	}
	m_pCurrent = pNewest;
	m_pCopy = nullptr;
	m_lightNew = false;
	gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, m_pCurrent->m_FBO);
	return true;
}

FrameBuffer * FrameBufferList::lightFind(u32 _address)
{
	for (FrameBuffers * pList : { &m_list, &m_light })
		for (FrameBuffer & b : *pList)
			if (!b.m_isDepthBuffer && b.m_startAddress <= _address && b.m_endAddress >= _address)
				return &b;
	return nullptr;
}

bool FrameBufferList::lightIsBuffer(u32 _address) const
{
	for (const FrameBuffers * pList : { &m_list, &m_light })
		for (const FrameBuffer & b : *pList)
			if (b.m_startAddress == _address)
				return b.m_isDepthBuffer || FBSplit_IsMain(b.m_startAddress, b.m_width, b.m_size);
	return false;
}

const FrameBuffer * FrameBufferList::lightUsed(const FBLightLoad & _load) const
{
	for (const FrameBuffers * pList : { &m_list, &m_light })
		for (const FrameBuffer & b : *pList) {
			if (b.m_startAddress > _load.address || b.m_endAddress < _load.address)
				continue;
			// another texel size: the full mode reads RDRAM (a block load is decided per tile)
			if ((_load.kind == FBLightLoad::Tile || _load.kind == FBLightLoad::Background) && _load.size != b.m_size)
				continue;
			// a main buffer: the light path draws it and keeps no reference
			const bool main = !b.m_isDepthBuffer && FBSplit_IsMain(b.m_startAddress, b.m_width, b.m_size);
			const bool texture = _load.kind != FBLightLoad::Background;
			if (main && texture && FBSplit_IdleMainStale(&b, _load.address, _load.bytes))
				continue;
			if (main || _load.kind == FBLightLoad::Sprite)
				return &b;
			if (texture && FBSplit_SavedCopy(&b, _load.address, _load.bytes))
				return &b;
			if (FBBc_LightSame(&b, _load.address, _load.rowBytes, _load.rows, _load.stride) &&
				!(texture && b.m_fbsDrawnStamp != 0 && FBSplit_StaleTexture(&b, _load.address, _load.bytes)))
				return &b;
		}
	return nullptr;
}

bool FrameBufferList::lightImage(u32 _address, u32 _width, u32 _size)
{
	FrameBuffer * pFrom = &m_list.front();
	if (pFrom->m_startAddress != _address) {
		auto it = std::find_if(m_light.begin(), m_light.end(),
			[_address](const FrameBuffer & _b) { return _b.m_startAddress == _address; });
		if (it == m_light.end())
			return false;
		FrameBuffer & to = *it;
		if (to.m_isDepthBuffer)
			return true;
		if (to.m_width != _width || to.m_size != _size || pFrom->m_width != _width || pFrom->m_size != _size ||
			to.m_scale != pFrom->m_scale || to.m_pTexture == nullptr || to.m_pTexture->width != pFrom->m_pTexture->width ||
			to.m_pTexture->height != pFrom->m_pTexture->height || to.m_fbsAllocSize != pFrom->m_fbsAllocSize ||
			!FBSplit_IsMain(_address, _width, _size))
			return false;
		std::swap(to.m_FBO, pFrom->m_FBO);
		std::swap(to.m_pTexture, pFrom->m_pTexture);
		std::swap(to.m_pTexture->address, pFrom->m_pTexture->address);
		std::swap(to.m_pDepthBuffer, pFrom->m_pDepthBuffer);
		// still the last picture until something is drawn
		to.m_fbsFrame = pFrom->m_fbsFrame;
		to.m_fbsLost = pFrom->m_fbsLost;
		m_lightNew = true;
		m_light.splice(m_light.end(), m_list, m_list.begin());
		m_list.splice(m_list.begin(), m_light, it);
		m_pCurrent = &to;
	} else if (pFrom->m_width != _width || pFrom->m_size != _size)
		return false;
	m_pCurrent->m_changed = true;
	m_pCurrent->m_fbsLastDraw = FBSplit_Frame();
	// (a re-run that draws leaves it, as setBufferChanged)
	if (!FBSplit_FullRerun() || m_pCurrent->m_fbsLastDrawVi == 0)
		m_pCurrent->m_fbsLastDrawVi = FBSplit_Vi();
	m_pCurrent->m_fbsLastDrawShown = FBSplit_ShownVi();
	m_pCurrent->m_fbsPicStamp = 0;	// no page checks in the light path
	return true;
}

void FrameBufferList::lightLeave()
{
	FrameBuffer * pNewest = &m_list.front();
	m_list.splice(m_list.end(), m_light);
	for (FrameBuffer & b : m_list) {
		b.m_copied = false;
		b.m_resolved = false;
		FBDrawn_Forget(&b);
		if (b.m_isDepthBuffer || !FBSplit_IsMain(b.m_startAddress, b.m_width, b.m_size))
			continue;
		b.m_readable = true;
		b.m_isMainBuffer = true;
		b.m_fbsFrame = pNewest->m_fbsFrame;
		b.m_fbsLost = pNewest->m_fbsLost;
		b.m_fbsStands = false;
		b.m_fbsKeptFrame = -1;
		FBLock_ChipDrew(b.m_startAddress, b.m_endAddress);
		if (&b == pNewest || b.m_pTexture == nullptr || b.m_pTexture->width != pNewest->m_pTexture->width ||
			b.m_pTexture->height != pNewest->m_pTexture->height)
			continue;
		// the pictures between are gone: the newest is the nearest to the one the game drew there
		Context::BlitFramebuffersParams blitParams;
		blitParams.readBuffer = pNewest->m_FBO;
		blitParams.drawBuffer = b.m_FBO;
		blitParams.srcX0 = blitParams.dstX0 = 0;
		blitParams.srcY0 = blitParams.dstY0 = 0;
		blitParams.srcX1 = blitParams.dstX1 = pNewest->m_pTexture->width;
		blitParams.srcY1 = blitParams.dstY1 = pNewest->m_pTexture->height;
		blitParams.mask = blitMask::COLOR_BUFFER;
		blitParams.filter = textureParameters::FILTER_NEAREST;
		gfxContext.blitFramebuffers(blitParams);
	}
	if (m_lightNew)
		pNewest->m_fbsLost = false;	// a new picture is about to replace it there
	m_lightNew = false;
	m_pCurrent = pNewest;
	gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, m_pCurrent->m_FBO);
}

u32 FrameBufferList::fbsRestoredVi = 0;

void FrameBufferList::fbsHoldBuffers()
{
	fbsDropHeld();
	_fbsDropAllAside();
	// split and lock modes only: plain frame buffer emulation and FBE off make every buffer again, as upstream
	// (plain FBE writes RDRAM, so what it keeps changes the game state)
	if (!FBSplit_Active())
		return;
	FBSplit_WindowChanged();
	// a multisampled buffer would need its resolve texture too: such buffers are made again, as upstream
	if (config.frameBufferEmulation.enable == 0 || config.video.multisampling != 0 || m_list.empty())
		return;
	// Which buffers outlive the rebuild goes by evidence, not by age (as RT64): every buffer in use now
	// (the colour image, the one the VI showed, a main buffer, one a tile samples) is held, and any buffer
	// a list drew whose RAM still holds at least half of its reference (FBByteCmp.h), newest draw first while
	// they fit in kHoldExtraPx native pixels (Mario Tennis draws its spectators and scoreboard once per point).
	const auto inUse = [&](const FrameBuffer & _b) -> bool {
		if (FBSplit_IsMain(_b.m_startAddress, _b.m_width, _b.m_size))
			return true;
		if (&_b == m_pCurrent || _b.m_startAddress == m_fbsLastShown)
			return true;
		for (u32 t = 0; t < 8; ++t) {
			const gDPTile & tile = gDP.tiles[t];
			if ((tile.textureMode == TEXTUREMODE_FRAMEBUFFER || tile.textureMode == TEXTUREMODE_FRAMEBUFFER_BG) &&
				tile.frameBufferAddress >= _b.m_startAddress && tile.frameBufferAddress <= _b.m_endAddress)
				return true;
		}
		return false;
	};
	const u32 kHoldExtraPx = 8 * 320 * 240;
	std::vector<const FrameBuffer *> extra;
	{
		std::vector<const FrameBuffer *> cand;
		for (const FrameBuffer & b : m_list) {
			if (inUse(b) || b.m_fbsLastDrawVi == 0)
				continue;
			if (FBBc_UnchangedPercent(&b) >= 50 || !FBBc_Has(&b))
				cand.push_back(&b);
		}
		std::sort(cand.begin(), cand.end(), [](const FrameBuffer * _a, const FrameBuffer * _b) {
			return _a->m_fbsLastDrawVi > _b->m_fbsLastDrawVi; });
		u32 budget = kHoldExtraPx;
		for (const FrameBuffer * b : cand) {
			const u32 px = b->m_width * std::max<u32>(b->m_height, 1);
			if (px > budget)
				continue;
			budget -= px;
			extra.push_back(b);
		}
	}
	u32 dropped = 0;
	for (auto it = m_list.begin(); it != m_list.end();) {
		const auto next = std::next(it);
		if (inUse(*it) || std::find(extra.begin(), extra.end(), &*it) != extra.end()) {
			it->fbsReleaseExtras();
			textureCache().holdFrameBufferTexture(it->m_pTexture);
			s_fbsHeld.splice(s_fbsHeld.end(), m_list, it);
		} else
			++dropped;
		it = next;
	}
	m_pCurrent = nullptr;
	m_pCopy = nullptr;
	if (FBSplit_LogOn()) {
		char line[64];
		std::snprintf(line, sizeof(line), "K held buffers=%u dropped=%u by_evidence=%u", static_cast<u32>(s_fbsHeld.size()), dropped,
			static_cast<u32>(extra.size()));
		FBSplit_LogText(line);
	}
}

void FrameBufferList::fbsRestoreBuffers()
{
	textureCache().restoreHeldTextures();
	if (s_fbsHeld.empty())
		return;
	for (FrameBuffer & b : s_fbsHeld)
		b.fbsRescale(b.newScale());
	const u32 count = static_cast<u32>(s_fbsHeld.size());
	m_list.splice(m_list.end(), s_fbsHeld);
	// FBSplit_Vi counts up at the end of each screen update, this one included
	fbsRestoredVi = FBSplit_Vi() + 2;
	gfxContext.bindFramebuffer(bufferTarget::FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	if (FBSplit_LogOn()) {
		char line[64];
		std::snprintf(line, sizeof(line), "K restored buffers=%u", count);
		FBSplit_LogText(line);
	}
}

void FrameBufferList::fbsDropHeld()
{
	// the held textures go back to the cache first, so that the buffers free them
	textureCache().restoreHeldTextures();
	s_fbsHeld.clear();
}

void FrameBufferList::fillRDRAM(s32 ulx, s32 uly, s32 lrx, s32 lry)
{
	if (m_pCurrent == nullptr)
		return;

	// RMG-K split mode: the fill stays on the GPU. Without the fill colour in
	// RDRAM the clear check can't work, so the buffer is judged by a snapshot
	// taken when the game leaves it (saveBuffer).
	if (FBSplit_Private()) {
		if (!g_fbLight)
			m_pCurrent->setDirty();
		return;
	}

	if (config.frameBufferEmulation.copyFromRDRAM !=0 && !m_pCurrent->m_isDepthBuffer)
		// Do not write to RDRAM color buffer if copyFromRDRAM enabled.
		return;

	ulx = static_cast<s32>(min(max(static_cast<f32>(ulx), gDP.scissor.ulx), gDP.scissor.lrx));
	lrx = static_cast<s32>(min(max(static_cast<f32>(lrx), gDP.scissor.ulx), gDP.scissor.lrx));
	uly = static_cast<s32>(min(max(static_cast<f32>(uly), gDP.scissor.uly), gDP.scissor.lry));
	lry = static_cast<s32>(min(max(static_cast<f32>(lry), gDP.scissor.uly), gDP.scissor.lry));

	const u32 stride = gDP.colorImage.width << gDP.colorImage.size >> 1;
	const u32 lowerBound = gDP.colorImage.address + static_cast<u32>(lry)*stride;
	if (lowerBound > RDRAMSize)
		lry -= (lowerBound - RDRAMSize) / stride;
	u32 ci_width_in_dwords = gDP.colorImage.width >> (3 - gDP.colorImage.size);
	ulx >>= (3 - gDP.colorImage.size);
	lrx >>= (3 - gDP.colorImage.size);
	u32 * dst = reinterpret_cast<u32*>(RDRAM + gDP.colorImage.address);
	dst += static_cast<u32>(uly) * ci_width_in_dwords;
	if (!isMemoryWritable(dst, lowerBound - gDP.colorImage.address))
		return;
	for (s32 y = uly; y < lry; ++y) {
		for (s32 x = ulx; x < lrx; ++x) {
			dst[x] = gDP.fillColor.color;
		}
		dst += ci_width_in_dwords;
	}

	m_pCurrent->setBufferClearParams(gDP.fillColor.color, ulx, uly, lrx, lry);
}

// ---- RMG-K lockstep: copies drawn from full-resolution snapshots ----

static std::list<FrameBuffer> s_lockCopies;
static const size_t kLockMaxCopies = 1024;
static u32 s_lockCopyGen = 0;   // FBLock_CopyGen: bumped when a copy or image is added
// copies dropped in the middle of a display list (FBLock_FindCopy): no longer matched, but their
// textures stay alive until the next frame starts (FBLock_ReapCopies), in case a tile or the
// texture cache still refers to one
static std::list<FrameBuffer> s_lockDead;

// The bytes [_from, _from + _n) as the game sees them: pages the core keeps inaccessible are read
// from its copy, so the plugin never faults on them.
static void _lockReadRdram(u8 * _out, u32 _from, u32 _n)
{
	while (_n > 0) {
		const u32 page = _from >> 12;
		const u32 k = std::min<u32>(_n, ((page + 1) << 12) - _from);
		const bool shadow = g_fbLockArmed != nullptr && page < g_fbLockPages && g_fbLockArmed[page] != 0;
		memcpy(_out, (shadow ? g_fbLockShadow : RDRAM) + _from, k);
		_out += k; _from += k; _n -= k;
	}
}


// A copy stands for the destination's bytes as they were when it was drawn: it is used
// for a texture load only while the loaded bytes are still exactly those.
static void _lockKeepBytes(FrameBuffer & _c)
{
	const u32 end = std::min(_c.m_endAddress, static_cast<u32>(RDRAMSize));
	if (_c.m_startAddress > end) {
		_c.m_lockBytes.clear();
		return;
	}
	_c.m_lockBytes.resize(end + 1 - _c.m_startAddress);
	_lockReadRdram(_c.m_lockBytes.data(), _c.m_startAddress, end + 1 - _c.m_startAddress);
}

bool FrameBuffer::lockCopyFrom(FrameBuffer & _src, u32 _dest, u32 _width, u32 _rows, u32 _srcX, u32 _srcY, bool _flip, bool _alpha)
{
	FBDrawn_Forget(this);
	if (config.video.multisampling != 0 || !Context::BlitFramebuffer)
		return false;
	m_lockImage = false;
	m_lockCover.clear();
	m_startAddress = _dest;
	m_width = _width;
	m_height = _rows;
	m_size = _src.m_size;
	m_scale = _src.m_scale;
	m_cfb = false;
	m_readable = true;
	m_lockCopy = true;
	updateEndAddress();
	// one texel of the picture on each side, where the picture has it: filtering at the copy's edge reads the
	// picture's neighbours (no dark grid between Mario Kart's course-screen pieces).
	// rows that run past the picture's right edge go on at the left of the next row, as RDRAM holds them
	// (Mario Golf copies 64-texel tiles from x = 8 in steps of 64: the last ones read 8 texels of the next row);
	// such a copy has no seam texels
	const bool wrap = _srcX + _width > _src.m_width;
	const u32 pad = wrap ? 0 : 1;
	if (wrap && (_flip || _srcX >= _src.m_width || _width > _src.m_width || _srcY + _rows + 1 > _src.m_height))
		return false;
	const u32 padLeft = std::min(pad, _srcX);
	const u32 padRight = _srcX + _width < _src.m_width ? std::min(pad, _src.m_width - (_srcX + _width)) : 0;
	const u32 srcHeight = _src.m_height;
	const u32 padTop = _flip ? (_srcY + 1 < srcHeight ? std::min(pad, srcHeight - 1 - _srcY) : 0) : std::min(pad, _srcY);
	const u32 padBottom = _flip ? (_srcY + 1 >= _rows ? std::min(pad, _srcY + 1 - _rows) : 0)
	                            : (_srcY + _rows < srcHeight ? std::min(pad, srcHeight - (_srcY + _rows)) : 0);
	m_lockPadLeft = padLeft;
	m_lockPadTop = padTop;
	const u16 texW = static_cast<u16>(static_cast<u32>(static_cast<f32>(_width + padLeft + padRight) * m_scale));
	const u16 texH = static_cast<u16>(static_cast<u32>(static_cast<f32>(_rows + padTop + padBottom) * m_scale));
	// a copy redrawn at the same place and size keeps its texture and FBO: only the blit runs
	const bool reuse = m_lockAllocated && m_pTexture->width == texW && m_pTexture->height == texH &&
		m_pTexture->format == _src.m_pTexture->format && m_pTexture->size == _src.m_pTexture->size;
	if (!reuse) {
		if (m_lockAllocated) {
			// a texture keeps the size and format it was made with
			_unbindTextures(*this);
			gDP.changed |= CHANGED_TMEM;
			textureCache().removeFrameBufferTexture(m_pTexture);
			m_pTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
		}
		_initTexture(static_cast<u16>(_width + padLeft + padRight), static_cast<u16>(_rows + padTop + padBottom),
		             _src.m_pTexture->format, _src.m_pTexture->size, m_pTexture);
		_setAndAttachTexture(m_FBO, m_pTexture, 0, false);
		m_lockAllocated = true;
		// a copy is small: sampling past its edge must not wrap to the other side
		Context::TexParameters texParams;
		texParams.handle = m_pTexture->name;
		texParams.target = textureTarget::TEXTURE_2D;
		texParams.textureUnitIndex = textureIndices::Tex[0];
		texParams.minFilter = textureParameters::FILTER_NEAREST;
		texParams.magFilter = textureParameters::FILTER_NEAREST;
		texParams.wrapS = textureParameters::WRAP_CLAMP_TO_EDGE;
		texParams.wrapT = textureParameters::WRAP_CLAMP_TO_EDGE;
		gfxContext.setTextureParameters(texParams);
	}

	Context::BlitFramebuffersParams blitParams;
	blitParams.readBuffer = _src.m_FBO;
	blitParams.drawBuffer = m_FBO;
	blitParams.srcX0 = static_cast<s32>((_srcX - padLeft) * m_scale);
	blitParams.srcX1 = static_cast<s32>((_srcX + _width + padRight) * m_scale);
	blitParams.dstX0 = 0;
	blitParams.dstX1 = m_pTexture->width;
	if (_flip) {
		// destination rows go up the screen: row 0 is source row _srcY
		blitParams.srcY0 = static_cast<s32>((_srcY + 1 - _rows - padBottom) * m_scale);
		blitParams.srcY1 = static_cast<s32>((_srcY + 1 + padTop) * m_scale);
		blitParams.dstY0 = m_pTexture->height;
		blitParams.dstY1 = 0;
	} else {
		blitParams.srcY0 = static_cast<s32>((_srcY - padTop) * m_scale);
		blitParams.srcY1 = static_cast<s32>((_srcY + _rows + padBottom) * m_scale);
		blitParams.dstY0 = 0;
		blitParams.dstY1 = m_pTexture->height;
	}
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.filter = textureParameters::FILTER_NEAREST;
	if (wrap) {
		const u32 first = _src.m_width - _srcX;	// texels in the first row's part
		blitParams.srcX1 = static_cast<s32>(_src.m_width * m_scale);
		blitParams.dstX1 = static_cast<s32>(first * m_scale);
		gfxContext.blitFramebuffers(blitParams);
		blitParams.srcX0 = 0;
		blitParams.srcX1 = static_cast<s32>((_width - first) * m_scale);
		blitParams.srcY0 = static_cast<s32>((_srcY + 1) * m_scale);
		blitParams.srcY1 = static_cast<s32>((_srcY + 1 + _rows) * m_scale);
		blitParams.dstX0 = static_cast<s32>(first * m_scale);
		blitParams.dstX1 = m_pTexture->width;
	}
	gfxContext.blitFramebuffers(blitParams);
	if (_alpha) {
		// the game stored these texels with bit 0 (the 5551 alpha) forced on
		gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, m_FBO);
		gfxContext.clearColorAlpha(0, 0, m_pTexture->width, m_pTexture->height, 1.0f);
		gDP.changed |= CHANGED_SCISSOR;
	}
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
	_lockKeepBytes(*this);
	m_fbsUsedShown = FBSplit_ShownVi();
	return true;
}

u32 FBLock_Snapshot(u32 _id)
{
	std::list<FrameBuffer> * keepActive = s_lockActive;
	s_lockActive = nullptr;    // the live buffers
	std::list<FrameBuffer> & snap = s_lockSnaps[_id];
	if (keepActive == &snap)
		keepActive = nullptr;
	snap.clear();
	u32 buffers[16 * 5];
	const u32 count = frameBufferList().lockMainBuffers(buffers, 16);
	for (u32 i = 0; i < count; ++i) {
		FrameBuffer * pSrc = frameBufferList().getBuffer(buffers[i * 5]);
		if (pSrc == nullptr || pSrc->m_pTexture == nullptr)
			continue;
		snap.emplace_back();
		if (!snap.back().lockCopyFrom(*pSrc, pSrc->m_startAddress, pSrc->m_width, pSrc->m_height, 0, 0, false, false))
			snap.pop_back();
	}
	s_lockActive = keepActive;
	const u32 n = static_cast<u32>(snap.size());
	if (n == 0)
		s_lockSnaps.erase(_id);
	return n;
}

bool FBLock_UseSnapshot(u32 _id)
{
	const auto it = s_lockSnaps.find(_id);
	s_lockActive = it != s_lockSnaps.end() ? &it->second : nullptr;
	return s_lockActive != nullptr;
}

FrameBuffer * FBLock_SnapshotBuffer(u32 _address)
{
	if (s_lockActive == nullptr)
		return nullptr;
	for (FrameBuffer & b : *s_lockActive)
		if (_address >= b.m_startAddress && _address <= b.m_endAddress)
			return &b;
	return nullptr;
}

u32 FBLock_SnapshotSources()
{
	const u32 n = FBLock_Snapshot(0);
	FBLock_UseSnapshot(0);
	return n;
}

// image parts are stamped with the shown count of the frame their record came from
static u32 s_lockStampBack = 0;
// From the active snapshot, else from the live buffer (lockstep: called right after
// the shown frame, when the live buffers hold the picture the game read). A copy at the same
// destination with the same size is redrawn in place (no allocation).
bool FBLock_AddCopy(u32 _srcAddress, u32 _dest, u32 _width, u32 _rows, u32 _srcX, u32 _srcY, bool _flip, bool _alpha)
{
	FrameBuffer * pSrc = nullptr;
	if (s_lockActive != nullptr) {
		for (FrameBuffer & b : *s_lockActive)
			if (b.m_startAddress == _srcAddress)
				pSrc = &b;
	} else {
		pSrc = frameBufferList().getBuffer(_srcAddress);
	}
	if (pSrc == nullptr || pSrc->m_pTexture == nullptr || _width == 0 || _rows == 0)
		return false;
	// a row past the right edge goes on at the left of the next row (FrameBuffer::lockCopyFrom), once at most
	if (_srcX >= pSrc->m_width || _width > pSrc->m_width || (_flip ? _srcY + 1 < _rows : _srcY + _rows > pSrc->m_height))
		return false;
	if (_srcX + _width > pSrc->m_width && (_flip || _srcY + _rows + 1 > pSrc->m_height))
		return false;
	const u32 end = _dest + ((_width * _rows) << pSrc->m_size >> 1) - 1;
	auto same = s_lockCopies.end();
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end(); ++it)
		if (!it->m_lockImage && it->m_startAddress == _dest && it->m_width == _width && it->m_height == _rows && it->m_size == pSrc->m_size)
			same = it;
	// copies it overlaps go to the dead list: their textures are freed when the next frame starts
	// (FBLock_ReapCopies), never while a texture unit may still be current on one
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end();) {
		auto next = std::next(it);
		if (it != same && it->m_startAddress <= end && it->m_endAddress >= _dest)
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, it);
		it = next;
	}
	if (same == s_lockCopies.end()) {
		// each copy is a texture, and each load looks through all of them: the oldest goes
		if (s_lockCopies.size() >= kLockMaxCopies)
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, s_lockCopies.begin());
		s_lockCopies.emplace_back();
		same = std::prev(s_lockCopies.end());
	}
	if (!same->lockCopyFrom(*pSrc, _dest, _width, _rows, _srcX, _srcY, _flip, _alpha)) {
		s_lockDead.splice(s_lockDead.end(), s_lockCopies, same);
		return false;
	}
	++s_lockCopyGen;
	FBSplit_NoteMainRead(*pSrc, s_lockStampBack);
	return true;
}

// ---- lock images ----
// A game may copy a picture into another buffer of the same layout, row by row and over several frames
// (Paper Mario's pause background). Such copies (destination = source + one fixed offset) become parts of
// one lock image the size of the buffer: the picture where the game copied it (m_lockCover 1), RDRAM's
// texels elsewhere. A load inside the image is served when at least half of its texels are the picture's
// (kLockImageMostly). A texel the game writes later is RDRAM's again.

static std::list<FrameBuffer> s_lockStaging;   // a native-size texture for RDRAM's texels (freed with the copies)
static const u32 kLockImageMostly = 2;          // served when covered texels * 2 >= the load's texels
static const u32 kLockImageMaxRuns = 256;       // more changed runs than this in one load: the image goes
// changed runs refreshed per frame over all images; past it the image that needs more goes
static const u32 kLockRefreshBudget = 1024;
// a part after this many frames without one starts the image over (an earlier scene's
// texels are RDRAM's again); an image that neither served a load nor took a part for kLockImageIdle frames goes
static const u32 kLockImageGap = 30;
static const u32 kLockImageIdle = 600;
static u32 s_lockRefreshFrame = 0xffffffff, s_lockRefreshRuns = 0;
static u32 _lockStamp()
{
	const u32 now = FBSplit_ShownVi();
	return now >= s_lockStampBack ? now - s_lockStampBack : 0;
}
void FBLock_StampBack(u32 _back)
{
	s_lockStampBack = _back;
}
u32 FBLock_StampedBack()
{
	return s_lockStampBack;
}
// image rows refreshed from RDRAM in one shown frame, loads and uncovers alike;
// false past the budget (the caller drops the image)
static bool _lockRefreshBudget(u32 _runs)
{
	const u32 frame = FBSplit_ShownVi();
	if (frame != s_lockRefreshFrame) {
		s_lockRefreshFrame = frame;
		s_lockRefreshRuns = 0;
	}
	s_lockRefreshRuns += _runs;
	return s_lockRefreshRuns <= kLockRefreshBudget;
}
static void _lockUnbind(const std::list<FrameBuffer> & _list);

// An image keeps its RDRAM bytes from its base rounded down to a word (m_lockBytes[0] is that word's first
// host byte). A 16-bit texel's bytes sit at its N64 address xor 2 in host RDRAM (words are byte-swapped);
// 16-bit images may start at a halfword (base % 4 == 2), 32-bit ones at a word.
static inline u32 _lockTexelHost(u32 _base, u32 _t, u32 _bpp)
{
	return _bpp == 2 ? (((_base + _t * 2) ^ 2) - (_base & ~3U)) : _t * 4;
}
// the whole words holding texels [_t0, _t1]: [*_a0, *_a1) in m_lockBytes
static inline void _lockTexelWords(u32 _base, u32 _t0, u32 _t1, u32 _bpp, u32 * _a0, u32 * _a1)
{
	*_a0 = ((_base & 3U) + _t0 * _bpp) & ~3U;
	*_a1 = ((_base & 3U) + (_t1 + 1) * _bpp + 3) & ~3U;
}

// the staging texture as it is (false: it must grow; under GL texture storage it is replaced)
bool FrameBuffer::lockStagingFit(u32 _width, u32 _height)
{
	if (m_lockAllocated && m_width >= _width && m_height >= _height)
		return true;
	if (m_lockAllocated)
		return false;
	m_width = std::max(m_width, _width);
	m_height = std::max(m_height, _height);
	m_scale = 1.0f;
	m_size = G_IM_SIZ_32b;
	m_startAddress = 0;
	_initTexture(static_cast<u16>(m_width), static_cast<u16>(m_height), G_IM_FMT_RGBA, G_IM_SIZ_32b, m_pTexture);
	_setAndAttachTexture(m_FBO, m_pTexture, 0, false);
	m_lockAllocated = true;
	return true;
}

static u32 _lockTexelRgba(const u8 * _bytes, u32 _offset, u32 _size)
{
	u32 r, g, b, a;
	if (_size == G_IM_SIZ_16b) {
		u16 c;
		memcpy(&c, _bytes + (_offset ^ 2), 2);
		r = (c >> 11) & 31;
		g = (c >> 6) & 31;
		b = (c >> 1) & 31;
		r = (r << 3) | (r >> 2);   // as the texture cache converts 5 bits (Five2Eight)
		g = (g << 3) | (g >> 2);
		b = (b << 3) | (b >> 2);
		a = (c & 1) != 0 ? 0xFF : 0;
	} else {
		u32 c;
		memcpy(&c, _bytes + _offset, 4);
		r = (c >> 24) & 0xFF;
		g = (c >> 16) & 0xFF;
		b = (c >> 8) & 0xFF;
		a = c & 0xFF;
	}
	return (a << 24) | (b << 16) | (g << 8) | r;
}

// RDRAM's texels of the rectangle (as the game sees them) into the staging texture, at native size
bool FrameBuffer::lockImageUpload(u32 _x, u32 _y, u32 _w, u32 _rows)
{
	if (_w == 0 || _rows == 0 || _x + _w > m_width || _y + _rows > m_height)
		return false;
	const FramebufferTextureFormats & fbTexFormats = gfxContext.getFramebufferTextureFormats();
	if (u32(fbTexFormats.colorType) != u32(datatype::UNSIGNED_BYTE))
		return false;
	if (!s_lockStaging.empty() && !s_lockStaging.front().lockStagingFit(m_width, m_height)) {
		// a larger image than the staging texture's: a new one (no re-init of fixed storage)
		const u32 w = std::max(s_lockStaging.front().m_width, m_width), h = std::max(s_lockStaging.front().m_height, m_height);
		_lockUnbind(s_lockStaging);
		s_lockStaging.clear();
		s_lockStaging.emplace_back();
		if (!s_lockStaging.front().lockStagingFit(w, h))
			return false;
	}
	if (s_lockStaging.empty())
		s_lockStaging.emplace_back();
	FrameBuffer & st = s_lockStaging.front();
	if (!st.lockStagingFit(m_width, m_height))
		return false;
	const u32 bpp = m_size == G_IM_SIZ_32b ? 4 : 2;
	const u32 stride = m_width * bpp;
	static std::vector<u8> row;
	static std::vector<u32> texels;
	texels.resize(static_cast<size_t>(_w) * _rows);
	row.resize(_w * bpp + 8);
	for (u32 r = 0; r < _rows; ++r) {
		const u32 from = m_startAddress + (_y + r) * stride + _x * bpp;
		const u32 aligned = from & ~3U;
		const u32 n = ((from - aligned) + _w * bpp + 3) & ~3U;
		if (aligned + n > RDRAMSize + 1)
			return false;
		_lockReadRdram(row.data(), aligned, n);
		for (u32 i = 0; i < _w; ++i)
			texels[r * _w + i] = _lockTexelRgba(row.data(), (from - aligned) + i * bpp, m_size);
	}
	Context::UpdateTextureDataParams updateParams;
	updateParams.handle = st.m_pTexture->name;
	updateParams.textureUnitIndex = textureIndices::Tex[0];
	updateParams.x = _x;
	updateParams.y = _y;
	updateParams.width = _w;
	updateParams.height = _rows;
	updateParams.format = fbTexFormats.colorFormat;
	updateParams.internalFormat = fbTexFormats.colorInternalFormat;
	updateParams.dataType = fbTexFormats.colorType;
	updateParams.data = texels.data();
	gfxContext.update2DTexture(updateParams);
	// the upload bound the staging texture to unit 0: the cache binds its own again at the next use
	textureCache().activateDummyCurrent(0);
	return true;
}

// the staging texture's rectangle (uploaded before) into the image, at its scale
void FrameBuffer::lockImageBlit(u32 _x, u32 _y, u32 _w, u32 _rows)
{
	FBDrawn_Forget(this);
	if (s_lockStaging.empty())
		return;
	Context::BlitFramebuffersParams blitParams;
	blitParams.readBuffer = s_lockStaging.front().m_FBO;
	blitParams.drawBuffer = m_FBO;
	blitParams.srcX0 = static_cast<s32>(_x);
	blitParams.srcX1 = static_cast<s32>(_x + _w);
	blitParams.srcY0 = static_cast<s32>(_y);
	blitParams.srcY1 = static_cast<s32>(_y + _rows);
	blitParams.dstX0 = static_cast<s32>(static_cast<f32>(_x) * m_scale);
	blitParams.dstX1 = static_cast<s32>(static_cast<f32>(_x + _w) * m_scale);
	blitParams.dstY0 = static_cast<s32>(static_cast<f32>(_y) * m_scale);
	blitParams.dstY1 = static_cast<s32>(static_cast<f32>(_y + _rows) * m_scale);
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.filter = textureParameters::FILTER_NEAREST;
	gfxContext.blitFramebuffers(blitParams);
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
}

// the RDRAM bytes of texels [_t, _t + _n) as they are now, each at its own host offset
void FrameBuffer::lockImageKeep(u32 _t, u32 _n)
{
	const u32 bpp = m_size == G_IM_SIZ_32b ? 4 : 2;
	if (_n == 0)
		return;
	u32 a0, a1;
	_lockTexelWords(m_startAddress, _t, _t + _n - 1, bpp, &a0, &a1);
	a1 = std::min<u32>(a1, static_cast<u32>(m_lockBytes.size()));
	if (a1 <= a0)
		return;
	static std::vector<u8> now;
	now.resize(a1 - a0);
	_lockReadRdram(now.data(), (m_startAddress & ~3U) + a0, a1 - a0);
	for (u32 t = _t; t < _t + _n; ++t) {
		const u32 o = _lockTexelHost(m_startAddress, t, bpp);
		if (o >= a0 && o + bpp <= a1)
			memcpy(m_lockBytes.data() + o, now.data() + (o - a0), bpp);
	}
}

// RDRAM's texels of the rectangle (as the game sees them) into the image, at its scale
bool FrameBuffer::lockImageRam(u32 _x, u32 _y, u32 _w, u32 _rows)
{
	if (!lockImageUpload(_x, _y, _w, _rows))
		return false;
	lockImageBlit(_x, _y, _w, _rows);
	for (u32 r = 0; r < _rows; ++r)
		lockImageKeep((_y + r) * m_width + _x, _w);
	return true;
}

bool FrameBuffer::lockImageInit(const FrameBuffer & _src, u32 _base)
{
	FBDrawn_Forget(this);
	if (config.video.multisampling != 0 || !Context::BlitFramebuffer || _src.m_pTexture == nullptr)
		return false;
	if ((_src.m_size != G_IM_SIZ_16b && _src.m_size != G_IM_SIZ_32b) || _src.m_width == 0 || _src.m_height == 0)
		return false;
	// bytes kept in whole words; a 16-bit image may start at a halfword
	const u32 align = _src.m_size == G_IM_SIZ_32b ? 3U : 1U;
	const u32 bytes = ((_base & 3U) + ((_src.m_width * _src.m_height) << _src.m_size >> 1) + 3) & ~3U;
	if ((_base & align) != 0 || (_base & ~3U) + bytes > RDRAMSize + 1)
		return false;
	m_lockCopy = true;
	m_lockImage = true;
	m_lockPartFrame = m_lockUsedFrame = _lockStamp();
	m_startAddress = _base;
	m_width = _src.m_width;
	m_height = _src.m_height;
	m_size = _src.m_size;
	m_scale = _src.m_scale;
	m_cfb = false;
	m_readable = true;
	m_lockPadLeft = 0;
	m_lockPadTop = 0;
	updateEndAddress();
	_initTexture(static_cast<u16>(m_width), static_cast<u16>(m_height), _src.m_pTexture->format, _src.m_pTexture->size, m_pTexture);
	_setAndAttachTexture(m_FBO, m_pTexture, 0, false);
	m_lockAllocated = true;
	Context::TexParameters texParams;
	texParams.handle = m_pTexture->name;
	texParams.target = textureTarget::TEXTURE_2D;
	texParams.textureUnitIndex = textureIndices::Tex[0];
	texParams.minFilter = textureParameters::FILTER_NEAREST;
	texParams.magFilter = textureParameters::FILTER_NEAREST;
	texParams.wrapS = textureParameters::WRAP_CLAMP_TO_EDGE;
	texParams.wrapT = textureParameters::WRAP_CLAMP_TO_EDGE;
	gfxContext.setTextureParameters(texParams);
	m_lockCover.assign(static_cast<size_t>(m_width) * m_height, 0);
	m_lockBytes.assign(bytes, 0);
	return lockImageRam(0, 0, m_width, m_height);
}

bool FrameBuffer::lockImagePart(FrameBuffer & _src, u32 _x, u32 _y, u32 _w, u32 _rows, bool _alpha)
{
	FBDrawn_Forget(this);
	if (_w == 0 || _rows == 0 || _x + _w > m_width || _y + _rows > m_height || _src.m_width != m_width ||
		_src.m_size != m_size || _src.m_scale != m_scale || _y + _rows > _src.m_height || _src.m_pTexture == nullptr)
		return false;
	const s32 x0 = static_cast<s32>(static_cast<f32>(_x) * m_scale);
	const s32 x1 = static_cast<s32>(static_cast<f32>(_x + _w) * m_scale);
	const s32 y0 = static_cast<s32>(static_cast<f32>(_y) * m_scale);
	const s32 y1 = static_cast<s32>(static_cast<f32>(_y + _rows) * m_scale);
	Context::BlitFramebuffersParams blitParams;
	blitParams.readBuffer = _src.m_FBO;
	blitParams.drawBuffer = m_FBO;
	blitParams.srcX0 = x0;
	blitParams.srcX1 = x1;
	blitParams.srcY0 = y0;
	blitParams.srcY1 = y1;
	blitParams.dstX0 = x0;
	blitParams.dstX1 = x1;
	blitParams.dstY0 = y0;
	blitParams.dstY1 = y1;
	blitParams.mask = blitMask::COLOR_BUFFER;
	blitParams.filter = textureParameters::FILTER_NEAREST;
	gfxContext.blitFramebuffers(blitParams);
	if (_alpha) {
		// the game stored these texels with bit 0 (the 5551 alpha) forced on
		gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, m_FBO);
		gfxContext.clearColorAlpha(x0, y0, x1 - x0, y1 - y0, 1.0f);
		gDP.changed |= CHANGED_SCISSOR;
	}
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
	for (u32 r = 0; r < _rows; ++r) {
		std::fill_n(m_lockCover.begin() + static_cast<std::ptrdiff_t>((_y + r) * m_width + _x), _w, static_cast<u8>(1));
		lockImageKeep((_y + r) * m_width + _x, _w);
	}
	// a re-run's older record never moves the stamps back
	const u32 stamp = _lockStamp();
	if (static_cast<s32>(stamp - m_lockPartFrame) > 0)
		m_lockPartFrame = stamp;
	if (static_cast<s32>(stamp - m_lockUsedFrame) > 0)
		m_lockUsedFrame = stamp;
	return true;
}

// a load of [_from, _from + _n) inside image _c: its texels the game wrote since are RDRAM's again;
// 1 served (mostly the picture's), 0 not served, -1 the image goes (too many changes)
static int _lockImageServe(FrameBuffer & _c, u32 _from, u32 _n)
{
	const u32 bpp = _c.m_size == G_IM_SIZ_32b ? 4 : 2;
	const u32 t0 = (_from - _c.m_startAddress) / bpp;
	const u32 t1 = (_from + _n - 1 - _c.m_startAddress) / bpp;
	u32 a0, a1;
	_lockTexelWords(_c.m_startAddress, t0, t1, bpp, &a0, &a1);
	if (a1 > _c.m_lockBytes.size() || t1 >= _c.m_lockCover.size())
		return 0;
	static std::vector<u8> now;
	now.resize(a1 - a0);
	_lockReadRdram(now.data(), (_c.m_startAddress & ~3U) + a0, a1 - a0);
	if (std::memcmp(now.data(), _c.m_lockBytes.data() + a0, a1 - a0) != 0) {
		// each texel compared at its own host offset
		auto changed = [&](u32 t) {
			const u32 o = _lockTexelHost(_c.m_startAddress, t, bpp);
			return std::memcmp(now.data() + (o - a0), _c.m_lockBytes.data() + o, bpp) != 0;
		};
		// the runs of changed texels, each within one row
		static std::vector<u32> runs;
		runs.clear();
		u32 xMin = _c.m_width, xMax = 0, yMin = _c.m_height, yMax = 0;
		for (u32 t = t0; t <= t1;) {
			if (!changed(t)) {
				++t;
				continue;
			}
			const u32 y = t / _c.m_width;
			u32 e = t + 1;
			while (e <= t1 && e / _c.m_width == y && changed(e))
				++e;
			if (runs.size() / 2 >= kLockImageMaxRuns)
				return -1;
			runs.push_back(t);
			runs.push_back(e);
			xMin = std::min(xMin, t % _c.m_width);
			xMax = std::max(xMax, (e - 1) % _c.m_width);
			yMin = std::min(yMin, y);
			yMax = std::max(yMax, y);
			t = e;
		}
		// a frame's refresh work is bounded; one upload per load, then a blit per run
		if (!runs.empty()) {
			if (!_lockRefreshBudget(static_cast<u32>(runs.size() / 2)))
				return -1;
			if (xMax < xMin || !_c.lockImageUpload(xMin, yMin, xMax + 1 - xMin, yMax + 1 - yMin))
				return -1;
			for (size_t i = 0; i < runs.size(); i += 2) {
				const u32 t = runs[i], e = runs[i + 1];
				std::fill(_c.m_lockCover.begin() + t, _c.m_lockCover.begin() + e, static_cast<u8>(0));
				_c.lockImageBlit(t % _c.m_width, t / _c.m_width, e - t, 1);
				_c.lockImageKeep(t, e - t);
			}
		}
	}
	u32 covered = 0;
	for (u32 t = t0; t <= t1; ++t)
		covered += _c.m_lockCover[t];
	if (covered * kLockImageMostly < t1 + 1 - t0)
		return 0;
	_c.m_lockUsedFrame = FBSplit_ShownVi();
	return 1;
}

bool FBLock_AddImagePart(u32 _srcAddress, u32 _base, u32 _x, u32 _y, u32 _w, u32 _rows, bool _alpha)
{
	FrameBuffer * pSrc = nullptr;
	if (s_lockActive != nullptr) {
		for (FrameBuffer & b : *s_lockActive)
			if (b.m_startAddress == _srcAddress)
				pSrc = &b;
	} else {
		pSrc = frameBufferList().getBuffer(_srcAddress);
	}
	if (pSrc == nullptr || pSrc->m_pTexture == nullptr || _w == 0 || _rows == 0)
		return false;
	if ((pSrc->m_size != G_IM_SIZ_16b && pSrc->m_size != G_IM_SIZ_32b) || _x + _w > pSrc->m_width || _y + _rows > pSrc->m_height)
		return false;
	const u32 bpp = pSrc->m_size == G_IM_SIZ_32b ? 4 : 2;
	const u32 end = _base + ((pSrc->m_width * pSrc->m_height) * bpp) - 1;
	const u32 partFrom = _base + (_y * pSrc->m_width + _x) * bpp;
	const u32 partTo = _base + ((_y + _rows - 1) * pSrc->m_width + _x + _w) * bpp - 1;
	auto img = s_lockCopies.end();
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end(); ++it)
		if (it->m_lockImage && it->m_startAddress == _base && it->m_width == pSrc->m_width && it->m_height == pSrc->m_height &&
			it->m_size == pSrc->m_size && it->m_scale == pSrc->m_scale)
			img = it;
	// copies under the new image (all of it when it is made, else the part) are older: they go
	const u32 killFrom = img == s_lockCopies.end() ? _base : partFrom;
	const u32 killTo = img == s_lockCopies.end() ? end : partTo;
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end();) {
		auto next = std::next(it);
		if (it != img && it->m_startAddress <= killTo && it->m_endAddress >= killFrom)
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, it);
		it = next;
	}
	if (img == s_lockCopies.end()) {
		s_lockCopies.emplace_back();
		img = std::prev(s_lockCopies.end());
		if (!img->lockImageInit(*pSrc, _base)) {
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, img);
			return false;
		}
	} else if (static_cast<s32>(_lockStamp() - img->m_lockPartFrame) > static_cast<s32>(kLockImageGap)) {
		// a new copy after a gap (the next opening): nothing of the earlier one stays the picture
		std::fill(img->m_lockCover.begin(), img->m_lockCover.end(), static_cast<u8>(0));
		if (!img->lockImageRam(0, 0, img->m_width, img->m_height)) {
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, img);
			return false;
		}
	}
	++s_lockCopyGen;
	FBSplit_NoteMainRead(*pSrc, s_lockStampBack);
	return img->lockImagePart(*pSrc, _x, _y, _w, _rows, _alpha);
}

void FBLock_KeepCopies(const u32 * _ranges, u32 _count)
{
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end();) {
		auto next = std::next(it);
		bool keep = false;
		for (u32 i = 0; i < _count && !keep; ++i)
			keep = it->m_startAddress >= _ranges[i * 2] && it->m_endAddress < _ranges[i * 2 + 1];
		if (!keep)
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, it);   // freed at the next reap
		it = next;
	}
}

// the loaded bytes (all of the copy for _bytes 0) are still the ones the copy stands for
static bool _lockCopyCurrent(const FrameBuffer & c, u32 _address, u32 _bytes)
{
	const u32 from = _bytes == 0 ? c.m_startAddress : _address;
	const u32 n = _bytes == 0 ? static_cast<u32>(c.m_lockBytes.size()) : _bytes;
	const u32 at = from - c.m_startAddress;
	if (at + n > c.m_lockBytes.size() || from + n > RDRAMSize + 1)
		return false;
	static std::vector<u8> now;
	now.resize(n);
	_lockReadRdram(now.data(), from, n);
	return std::memcmp(now.data(), c.m_lockBytes.data() + at, n) == 0;
}

FrameBuffer * FBLock_FindCopy(u32 _address, u32 _bytes, u32 _imageBytes, u32 _imageWidth, bool _imagesOnly)
{
	// the size of a tile below the scissor wraps below zero (gDPLoadTile)
	if (_bytes > RDRAMSize || _imageBytes > RDRAMSize)
		return nullptr;
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end(); ++it) {
		if (_imagesOnly && !it->m_lockImage)
			continue;
		if (it->m_lockImage) {
			// a lock image serves a load (or a background of _imageBytes) inside it, of its
			// row width, when most of the load's texels are the picture's
			const u32 n = _bytes != 0 ? _bytes : _imageBytes;
			if (n == 0 || _address < it->m_startAddress || _address + n - 1 > it->m_endAddress)
				continue;
			if (_imageWidth != 0 && _imageWidth != it->m_width)
				return nullptr;
			const int served = _lockImageServe(*it, _address, n);
			if (served > 0) {
				it->m_fbsUsedShown = FBSplit_ShownVi();
				return &*it;
			}
			if (served < 0)
				s_lockDead.splice(s_lockDead.end(), s_lockCopies, it);
			return nullptr;
		}
		if (_address >= it->m_startAddress && _address + (_bytes == 0 ? 1 : _bytes) - 1 <= it->m_endAddress) {
			// a tile load of another row width than the copy's reads its bytes in another layout: the copy's
			// texture is no such texture (the provenance composer places each texel by its bytes)
			if (_imageWidth != 0 && _imageWidth != it->m_width && _bytes > _imageWidth * 2)
				return nullptr;
			if (_lockCopyCurrent(*it, _address, _bytes)) {
				it->m_fbsUsedShown = FBSplit_ShownVi();
				return &*it;
			}
			// the game wrote other bytes there: the copy is gone for good (a later
			// write of the same bytes must not bring an old picture back); its texture
			// is freed when the next frame starts
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, it);
			return nullptr;
		}
	}
	return nullptr;
}

// RMG-K provenance (FBProv.cpp): composed copies live with the other copies (FBLock_FindCopy serves
// later loads of the same bytes; uncover, keep and reap treat them as plain copies)
FrameBuffer * FBLock_AdoptCopy(u32 _start, u32 _end)
{
	for (FrameBuffer & c : s_lockCopies)
		if (!c.m_lockImage && c.m_startAddress == _start && c.m_endAddress == _end) {
			c.m_fbsUsedShown = FBSplit_ShownVi();
			return &c;
		}
	s_lockCopies.emplace_back();
	s_lockCopies.back().m_fbsUsedShown = FBSplit_ShownVi();
	return &s_lockCopies.back();
}

void FBLock_DropCopy(FrameBuffer * _c)
{
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end(); ++it)
		if (&*it == _c) {
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, it);
			return;
		}
}

// RMG-K split mode: the chip drew into [_start, _end] of RDRAM on a shown frame, so plain and composed
// copies there go (textures freed at the next reap) even while RDRAM still holds their bytes; images
// keep their per-texel rule. Once per drawn range per display list.
void FBLock_ChipDrew(u32 _start, u32 _end)
{
	FBProv_ChipDrew(_start, _end);
	if (s_lockCopies.empty() || _end < _start)
		return;
	static u32 s_serial = 0, s_gen = 0, s_lo = 1, s_hi = 0;
	if (s_serial == FBSplit_CallSerial() && s_gen == s_lockCopyGen && _start >= s_lo && _end <= s_hi)
		return;
	s_serial = FBSplit_CallSerial();
	s_gen = s_lockCopyGen;
	s_lo = _start;
	s_hi = _end;
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end();) {
		auto next = std::next(it);
		if (!it->m_lockImage && it->m_startAddress <= _end && it->m_endAddress >= _start) {
			if (FBSplit_LogOn()) {
				char line[160];
				snprintf(line, sizeof(line), "S retire copy=%06x..%06x w=%u h=%u drawn=%06x..%06x",
					it->m_startAddress, it->m_endAddress, it->m_width, it->m_height, _start, _end);
				FBSplit_LogText(line);
			}
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, it);
		}
		it = next;
	}
}

u32 FBLock_PlainCopiesIn(u32 _lo, u32 _hi, FrameBuffer ** _out, u32 _max)
{
	u32 n = 0;
	for (FrameBuffer & c : s_lockCopies) {
		if (n >= _max)
			break;
		if (c.m_lockImage || c.m_size != G_IM_SIZ_16b || c.m_width == 0 || c.m_height == 0 || c.m_pTexture == nullptr ||
			c.m_startAddress >= _hi || c.m_endAddress < _lo)
			continue;
		c.m_fbsUsedShown = FBSplit_ShownVi();
		_out[n++] = &c;
	}
	return n;
}

void FBLock_CopyPages(u32 (& _pages)[64])
{
	for (const FrameBuffer & c : s_lockCopies)
		for (u32 page = c.m_startAddress >> 12; page <= std::min(c.m_endAddress >> 12, 2047u); ++page)
			_pages[page >> 5] |= 1U << (page & 31);
}

u32 FBLock_CopyGen()
{
	return s_lockCopyGen;
}

// the game wrote [_start, _start + _bytes) with something that is not a copy of the
// picture (lockstep dropped or the frontend refused that copy). Plain copies over it go; an image's texels
// there are RDRAM's again, and an image with no picture texels left goes.
void FBLock_Uncover(u32 _start, u32 _bytes)
{
	if (_bytes == 0)
		return;
	const u32 end = _start + _bytes - 1;
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end();) {
		auto next = std::next(it);
		if (it->m_startAddress > end || it->m_endAddress < _start) {
			it = next;
			continue;
		}
		if (!it->m_lockImage) {
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, it);
			it = next;
			continue;
		}
		FrameBuffer & c = *it;
		const u32 bpp = c.m_size == G_IM_SIZ_32b ? 4 : 2;
		const u32 from = std::max(_start, c.m_startAddress), to = std::min(end, c.m_endAddress);
		const u32 t0 = (from - c.m_startAddress) / bpp, t1 = std::min<u32>((to - c.m_startAddress) / bpp,
			static_cast<u32>(c.m_lockCover.size()) - 1);
		bool ok = true;
		for (u32 t = t0; t <= t1 && ok;) {
			// one row's run at a time
			const u32 y = t / c.m_width, x = t % c.m_width;
			const u32 e = std::min<u32>(t1 + 1, (y + 1) * c.m_width);
			bool any = false;
			for (u32 u = t; u < e && !any; ++u)
				any = c.m_lockCover[u] != 0;
			if (any) {
				std::fill(c.m_lockCover.begin() + t, c.m_lockCover.begin() + e, static_cast<u8>(0));
				// under the per-frame refresh budget; past it the image goes
				ok = _lockRefreshBudget(1) && c.lockImageRam(x, y, e - t, 1);
			}
			t = e;
		}
		if (!ok || std::find(c.m_lockCover.begin(), c.m_lockCover.end(), static_cast<u8>(1)) == c.m_lockCover.end())
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, it);
		it = next;
	}
}

bool FBLock_CopyAt(u32 _address, u32 * _start)
{
	for (const FrameBuffer & c : s_lockCopies)
		if (_address >= c.m_startAddress && _address <= c.m_endAddress) {
			*_start = c.m_startAddress;
			return true;
		}
	return false;
}

FrameBuffer * FBLock_GetCopy(u32 _start)
{
	for (FrameBuffer & c : s_lockCopies)
		if (c.m_startAddress == _start)
			return &c;
	return nullptr;
}

FrameBuffer * FBLock_TileBuffer(u32 _address, bool _fromCopy)
{
	if (FBSplit_Lock()) {
		if (FrameBuffer * pCopy = FBLock_GetCopy(_address))
			return pCopy;
		if (_fromCopy) {
			// retired in this frame (the chip drew over its destination): TMEM still holds what the tile
			// loaded, and the copy's texture lives until the frame-end reap; never the list's buffer at the
			// address, which may be the one being drawn
			for (auto it = s_lockDead.rbegin(); it != s_lockDead.rend(); ++it)
				if (it->m_startAddress == _address)
					return &*it;
			return nullptr;
		}
	}
	return frameBufferList().getBuffer(_address);
}

FrameBuffer * FBLock_TileBufferById(u32 _id, bool _fromCopy)
{
	if (_id == 0)
		return nullptr;
	if (!_fromCopy)
		return frameBufferList().findById(_id);
	for (FrameBuffer & c : s_lockCopies)
		if (c.m_lmId == _id)
			return &c;
	// retired in this frame (the chip drew over its destination): its texture lives until the frame-end reap
	for (FrameBuffer & c : s_lockDead)
		if (c.m_lmId == _id)
			return &c;
	return nullptr;
}

static void _lockUnbind(const std::list<FrameBuffer> & _list)
{
	for (const FrameBuffer & c : _list)
		_unbindTextures(c);
}

void FBLock_ReapCopies()
{
	// images unused for kLockImageIdle frames go, as the other dynamic state expires
	const u32 frame = FBSplit_ShownVi();
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end();) {
		auto next = std::next(it);
		if (it->m_lockImage && frame - it->m_lockUsedFrame > kLockImageIdle)
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, it);
		it = next;
	}
	if (s_lockDead.empty())
		return;
	_lockUnbind(s_lockDead);
	s_lockDead.clear();
}

// fbsLimit: at a high resolution more, for 24 full-size pictures (some games come back to one after many others)
static const u64 kPictureBytes = 256U << 20, kPictureMost = 1024U << 20;
static const u32 kPictures = 24;

void FrameBufferList::fbsLimit()
{
	const auto bytes = [](const FrameBuffer & _b) {
		u64 n = 0;
		for (const CachedTexture * p : { _b.m_pTexture, _b.m_pResolveTexture, _b.m_pSubTexture, _b.m_pFrameBufferCopyTexture, _b.m_pDepthTexture })
			n += p != nullptr ? static_cast<u64>(p->width) * p->height * 4 : 0;
		return n;
	};
	const u32 now = FBSplit_ShownVi();
	const u64 saved = FBProv_Bytes(false);
	u64 total = saved, largest = 0;
	for (const FrameBuffers * pList : { &m_list, &m_fbsAside, &s_lockCopies })
		for (const FrameBuffer & b : *pList) {
			total += bytes(b);
			if (b.m_pTexture != nullptr)
				largest = std::max(largest, static_cast<u64>(b.m_pTexture->width) * b.m_pTexture->height * 4);
		}
	const u64 limit = std::max(kPictureBytes, std::min(kPictures * largest, kPictureMost));
	if (FBSplit_Active() && total > limit)
		total -= saved - FBProv_Bytes(true);
	while (FBSplit_Active() && total > limit) {
		FrameBuffers * pFrom = nullptr;
		FrameBuffers::iterator oldest;
		u32 most = kUnusedUpdates;
		for (FrameBuffers * pList : { &m_list, &s_lockCopies })
			for (auto it = pList->begin(); it != pList->end(); ++it) {
				const u32 unused = std::min({ now - it->m_fbsUsedShown, now - it->m_fbsLastDrawShown, now - it->m_lockPartFrame });
				if (unused > most && &*it != m_pCurrent && &*it != m_pCopy) {
					pFrom = pList;
					oldest = it;
					most = unused;
				}
			}
		if (pFrom == nullptr)
			return;		// the game uses all of them
		total -= bytes(*oldest);
		if (FBSplit_LogOn()) {
			char line[96];
			std::snprintf(line, sizeof(line), "A limit buf=%06x-%06x w=%u unused=%u left=%u MB", oldest->m_startAddress, oldest->m_endAddress,
				oldest->m_width, most, static_cast<u32>(total >> 20));
			FBSplit_LogText(line);
		}
		if (pFrom == &s_lockCopies)
			s_lockDead.splice(s_lockDead.end(), s_lockCopies, oldest);
		else {
			_unbindTextures(*oldest);
			gDP.changed |= CHANGED_TMEM;
			m_list.erase(oldest);
		}
	}
}

// A window change (the GL context stays, every buffer and cached texture is made again): the copies
// of the picture stay, with their textures and FBOs. Split mode keeps what the game copied only here
// (a picture drawn from copies right after the change, such as Smash's stage-exit wipe, needs them).
// Lock images are made again from RDRAM.
static std::list<FrameBuffer> s_lockHeld;
void FBLock_HoldCopies()
{
	if (!FBSplit_Lock())
		return;
	for (auto it = s_lockCopies.begin(); it != s_lockCopies.end();) {
		auto next = std::next(it);
		if (!it->m_lockImage && it->m_pTexture != nullptr) {
			textureCache().holdFrameBufferTexture(it->m_pTexture);
			s_lockHeld.splice(s_lockHeld.end(), s_lockCopies, it);
		}
		it = next;
	}
}

void FBLock_RestoreCopies()
{
	textureCache().restoreHeldTextures();
	if (s_lockHeld.empty())
		return;
	s_lockCopies.splice(s_lockCopies.end(), s_lockHeld);
	++s_lockCopyGen;
}

// every copy and snapshot goes (lockstep start, emulation end): through the same unbinding as a reap
void FBLock_ClearCopies()
{
	s_lockDead.splice(s_lockDead.end(), s_lockCopies);
	for (auto & snap : s_lockSnaps)
		s_lockDead.splice(s_lockDead.end(), snap.second);
	FBLock_ReapCopies();
	s_lockSnaps.clear();
	s_lockActive = nullptr;
	s_lockStaging.clear();
}

u32 FBLock_CopyCount()
{
	return static_cast<u32>(s_lockCopies.size());
}

bool FrameBuffer_ActivateBufferTexture(u32 t, u32 _bufId, bool _fromCopy)
{
	FrameBuffer * pBuffer = FBLock_TileBufferById(_bufId, _fromCopy);
	CachedTexture *pTexture = pBuffer != nullptr ? pBuffer->getTexture(t) : nullptr;
	if (pTexture == nullptr) {
		// lockstep: the tile's copy is gone: no texture, not the old one or a freed one
		if (_fromCopy) {
			textureCache().activateDummyCurrent(t);
			return true;
		}
		// the buffer is gone: the tile is decoded from TMEM
		return false;
	}

//	frameBufferList().renderBuffer(pBuffer->m_startAddress);
	textureCache().activateTexture(t, pTexture);
	gDP.changed |= CHANGED_FB_TEXTURE;
	return true;
}

void FrameBuffer_ActivateBufferTextureByAddress(u32 t, u32 _frameBufferAddress)
{
	FrameBuffer * pBuffer = FBLock_TileBuffer(_frameBufferAddress, false);
	CachedTexture *pTexture = pBuffer != nullptr ? pBuffer->getTexture(t) : nullptr;
	if (pTexture == nullptr)
		return;
	textureCache().activateTexture(t, pTexture);
	gDP.changed |= CHANGED_FB_TEXTURE;
}

void FrameBuffer_ActivateBufferTextureBG(u32 t, u32 _frameBufferAddress, bool _fromCopy)
{
	FrameBuffer * pBuffer = FBLock_TileBuffer(_frameBufferAddress, _fromCopy);
	CachedTexture *pTexture = pBuffer != nullptr ? pBuffer->getTextureBG() : nullptr;
	if (pTexture == nullptr) {
		if (FBSplit_Lock())
			textureCache().activateDummyCurrent(t);
		return;
	}

//	frameBufferList().renderBuffer(pBuffer->m_startAddress);
	textureCache().activateTexture(t, pTexture);
	gDP.changed |= CHANGED_FB_TEXTURE;
}

// RMG-K: on while a session has to stay in sync with other machines. A copy
// that isn't synchronous hands the game the picture of the copy before, which
// can be from a frame a rollback has discarded since.
static bool s_syncCopies = false;

void FrameBuffer_SetSyncCopies(bool _on)
{
	s_syncCopies = _on;
}

void FrameBuffer_CopyToRDRAM(u32 _address, bool _sync)
{
	ColorBufferToRDRAM::get().copyToRDRAM(_address, _sync || s_syncCopies);
}

void FrameBuffer_CopyChunkToRDRAM(u32 _address)
{
	ColorBufferToRDRAM::get().copyChunkToRDRAM(_address);
}

bool FrameBuffer_CopyDepthBuffer( u32 address )
{
	FrameBufferList & fblist = frameBufferList();
	FrameBuffer * pCopyBuffer = fblist.getCopyBuffer();
	if (pCopyBuffer != nullptr) {
		// This code is mainly to emulate Zelda MM camera.
		ColorBufferToRDRAM::get().copyToRDRAM(pCopyBuffer->m_startAddress, true);
		pCopyBuffer->m_RdramCopy.resize(0); // To disable validity check by RDRAM content. CPU may change content of the buffer for some unknown reason.
		fblist.setCopyBuffer(nullptr);
		return true;
	}

	if (DepthBufferToRDRAM::get().copyToRDRAM(address)) {
		fblist.depthBufferCopyRdram();
		return true;
	}

	return false;
}

bool FrameBuffer_CopyDepthBufferChunk(u32 address)
{
	return DepthBufferToRDRAM::get().copyChunkToRDRAM(address);
}

void FrameBuffer_CopyFromRDRAM(u32 _address, bool _bCFB)
{
	RDRAMtoColorBuffer::get().copyFromRDRAM(_address, _bCFB);
}

void FrameBuffer_AddAddress(u32 address, u32 _size)
{
	RDRAMtoColorBuffer::get().addAddress(address, _size);
}

u32 cutHeight(u32 _address, u32 _height, u32 _stride)
{
	return _cutHeight(_address, _height, _stride);
}

void calcCoordsScales(const FrameBuffer * _pBuffer, f32 & _scaleX, f32 & _scaleY)
{
	const u32 bufferWidth = _pBuffer != nullptr ? _pBuffer->m_width : VI.width;
	const u32 bufferHeight = VI_GetMaxBufferHeight(static_cast<u16>(bufferWidth));
	_scaleX = 1.0f / f32(bufferWidth);
	_scaleY = 1.0f / f32(bufferHeight);
}
