#include "RDRAMtoColorBuffer.h"

#include <FrameBufferInfo.h>
#include <FrameBuffer.h>
#include <Combiner.h>
#include <Textures.h>
#include <Config.h>
#include <Log.h>
#include <N64.h>
#include <VI.h>
#include <FrameBufferSplit.h>
#include <FBByteCmp.h>
#include <FBDrawnRead.h>

#include <Graphics/Context.h>
#include <Graphics/Parameters.h>
#include <DisplayWindow.h>
#include <algorithm>

using namespace graphics;

RDRAMtoColorBuffer::RDRAMtoColorBuffer()
	: m_pCurBuffer(nullptr)
	, m_pTexture(nullptr)
	, m_pbuf(nullptr) {
}

RDRAMtoColorBuffer & RDRAMtoColorBuffer::get()
{
	static RDRAMtoColorBuffer toCB;
	return toCB;
}

void RDRAMtoColorBuffer::init()
{
	const FramebufferTextureFormats & fbTexFormats = gfxContext.getFramebufferTextureFormats();

	m_pTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
	m_pTexture->format = G_IM_FMT_RGBA;
	m_pTexture->size = 2;
	m_pTexture->clampS = 1;
	m_pTexture->clampT = 1;
	m_pTexture->frameBufferTexture = CachedTexture::fbOneSample;
	m_pTexture->maskS = 0;
	m_pTexture->maskT = 0;
	m_pTexture->mirrorS = 0;
	m_pTexture->mirrorT = 0;
	m_pTexture->width = 640;
	m_pTexture->height = 580;
	m_pTexture->textureBytes = m_pTexture->width * m_pTexture->height * fbTexFormats.colorFormatBytes;

	m_pTexture->hdRatioS = 1.0f;
	m_pTexture->hdRatioT = 1.0f;

	Context::InitTextureParams initParams;
	initParams.handle = m_pTexture->name;
	initParams.width = m_pTexture->width;
	initParams.height = m_pTexture->height;
	initParams.internalFormat = fbTexFormats.colorInternalFormat;
	initParams.format = fbTexFormats.colorFormat;
	initParams.dataType = fbTexFormats.colorType;
	gfxContext.init2DTexture(initParams);

	Context::TexParameters setParams;
	setParams.handle = m_pTexture->name;
	setParams.target = textureTarget::TEXTURE_2D;
	setParams.textureUnitIndex = textureIndices::Tex[0];
	setParams.minFilter = textureParameters::FILTER_LINEAR;
	setParams.magFilter = textureParameters::FILTER_LINEAR;
	gfxContext.setTextureParameters(setParams);

	m_pbuf = (u8*)malloc(m_pTexture->textureBytes);
	if (m_pbuf == nullptr)
		LOG(LOG_ERROR, "RDRAMtoColorBuffer::init: failed to allocate %u bytes; "
			"copying from RDRAM will be disabled", m_pTexture->textureBytes);
}

void RDRAMtoColorBuffer::destroy()
{
	if (m_pTexture != nullptr) {
		textureCache().removeFrameBufferTexture(m_pTexture);
		m_pTexture = nullptr;
	}
	free(m_pbuf);
	m_pbuf = nullptr;
}

void RDRAMtoColorBuffer::addAddress(u32 _address, u32 _size)
{
	if (m_pCurBuffer == nullptr) {
		m_pCurBuffer = frameBufferList().findBuffer(_address);
		if (m_pCurBuffer == nullptr)
			return;
	}

	// pixelSize is bytes per pixel, and it is zero for a 4bpp buffer, where a
	// pixel is half a byte. Only the modulo is undefined in that case; the
	// size comparison before it still short circuits correctly. Such a buffer
	// never reaches _copyFromRDRAM anyway, since copyFromRDRAM rejects
	// anything below G_IM_SIZ_16b, so ignoring the write is the right answer.
	const u32 pixelSize = 1 << m_pCurBuffer->m_size >> 1;
	if (_size != pixelSize && (pixelSize == 0 || (_address%pixelSize) > 0))
		return;
	m_vecAddress.push_back(_address);
	gDP.colorImage.changed = TRUE;
}

// Write the whole buffer
template <typename TSrc>
bool _copyBufferFromRdram(const u8 * _src, u32 _address, u32* _dst, u32(*converter)(TSrc _c, bool _bCFB), u32 _xor, u32 _x0, u32 _y0, u32 _width, u32 _height, bool _fullAlpha)
{
	if ((_address & 1) != 0)
		return false;
	const TSrc * src = reinterpret_cast<const TSrc*>(_src);
	const u32 bound = (RDRAMSize + 1 - _address) >> (sizeof(TSrc) / 2);
	TSrc col;
	u32 idx;
	u32 summ = 0;
	u32 dsty = 0;
	const u32 y1 = _y0 + _height;
	for (u32 y = _y0; y < y1; ++y) {
		for (u32 x = _x0; x < _width; ++x) {
			idx = (x + y *_width) ^ _xor;
			if (idx >= bound)
				break;
			col = src[idx];
			summ += col;
			_dst[x + dsty*_width] = converter(col, _fullAlpha);
		}
		++dsty;
	}

	return summ != 0;
}

// Write only pixels provided with FBWrite
// (RMG-K: into rows _y0 .. _y0 + _height - 1 of the picture, as rows 0 .. _height - 1 of _dst)
template <typename TSrc>
bool _copyPixelsFromRdram(const u8 * _src, u32 _address, const std::vector<u32> & _vecAddress, u32* _dst, u32(*converter)(TSrc _c, bool _bCFB), u32 _xor, u32 _width, u32 _height, bool _fullAlpha, u32 _y0 = 0)
{
	memset(_dst, 0, _width*_height*sizeof(u32));
	const TSrc * src = reinterpret_cast<const TSrc*>(_src);
	const u32 szPixel = sizeof(TSrc);
	const size_t numPixels = _vecAddress.size();
	TSrc col;
	u32 summ = 0;
	u32 idx, w, h;
	const u32 first = _y0 * _width, stop = (_y0 + _height) * _width;
	for (size_t i = 0; i < numPixels; ++i) {
		if (_vecAddress[i] < _address)
			return false;
		idx = (_vecAddress[i] - _address) / szPixel;
		w = idx % _width;
		h = idx / _width;
		if (h > _y0 + _height)
			return false;
		const u32 at = (w + h * _width) ^ _xor;
		if (at < first || at >= stop)
			continue;
		col = src[idx];
		summ += col;
		_dst[at - first] = converter(col, _fullAlpha);
	}

	return summ != 0;
}

static
u32 RGBA16ToABGR32(u16 col, bool _fullAlpha)
{
	u32 r, g, b, a;
	r = ((col >> 11) & 31) << 3;
	g = ((col >> 6) & 31) << 3;
	b = ((col >> 1) & 31) << 3;
	if (_fullAlpha)
		a = 0xFF;
	else
		a = (col & 1) > 0 ? 0xFF : 0U;
	return ((a << 24) | (b << 16) | (g << 8) | r);
}

static
u32 RGBA32ToABGR32(u32 col, bool _fullAlpha)
{
	u32 r, g, b, a;
	r = (col >> 24) & 0xff;
	g = (col >> 16) & 0xff;
	b = (col >> 8) & 0xff;
	if (_fullAlpha)
		a = 0xFF;
	else
		a = col & 0xFF;
	return ((a << 24) | (b << 16) | (g << 8) | r);
}

void RDRAMtoColorBuffer::_copyFromRDRAM(u32 _height, bool _fullAlpha, bool _force, u32 _y0, bool _point)
{
	Cleaner cleaner(this);

	// init() may have failed to allocate the staging buffer. Everything below
	// writes through it, either directly or as the source of the texture
	// upload, so there is nothing sensible to do without it.
	if (m_pbuf == nullptr)
		return;

	const u32 address = m_pCurBuffer->m_startAddress;
	const u32 width = m_pCurBuffer->m_width;
	const u32 height = _height;

	const u32 x0 = 0;
	const u32 y0 = m_vecAddress.empty() ? 0 : _y0;

	const bool bUseAlpha = !_fullAlpha && m_pCurBuffer->m_changed;

	const FramebufferTextureFormats & fbTexFormats = gfxContext.getFramebufferTextureFormats();

	u32 * pDst = nullptr;
	std::unique_ptr<u8[]> dstData;

	//If not using float, the initial coversion will already be correct
	if (fbTexFormats.colorType == datatype::FLOAT) {
		const u32 initialDataSize = width*height * 4;
		dstData = std::unique_ptr<u8[]>(new u8[initialDataSize]);
		pDst = reinterpret_cast<u32*>(dstData.get());
	} else {
		pDst = reinterpret_cast<u32*>(m_pbuf);
	}

	// lockstep: pages the core keeps inaccessible are read from its copy
	const u8 * src = RDRAM + address;
	static std::vector<u8> s_lockView;
	if (g_fbLockArmed != nullptr && address <= RDRAMSize) {
		// every size but 16 bit is read as 32 bit below
		const u32 pixelBytes = m_pCurBuffer->m_size == G_IM_SIZ_16b ? 2 : 4;
		const u32 bytes = std::min<u32>(RDRAMSize + 1 - address, width * (y0 + height + 1) * pixelBytes);
		s_lockView.resize(bytes + 8);
		for (u32 at = 0; at < bytes;) {
			const u32 a = address + at;
			const u32 page = a >> 12;
			const u32 n = std::min<u32>(bytes - at, 4096 - (a & 4095));
			const bool armed = page < g_fbLockPages && g_fbLockArmed[page];
			memcpy(s_lockView.data() + at, (armed ? g_fbLockShadow : RDRAM) + a, n);
			at += n;
		}
		src = s_lockView.data();
	}
	bool bCopy;
	if (m_vecAddress.empty()) {
		if (m_pCurBuffer->m_size == G_IM_SIZ_16b)
			bCopy = _copyBufferFromRdram<u16>(src, address, pDst, RGBA16ToABGR32, 1, x0, y0, width, height, _fullAlpha);
		else
			bCopy = _copyBufferFromRdram<u32>(src, address, pDst, RGBA32ToABGR32, 0, x0, y0, width, height, _fullAlpha);
	} else {
		if (m_pCurBuffer->m_size == G_IM_SIZ_16b)
			bCopy = _copyPixelsFromRdram<u16>(src, address, m_vecAddress, pDst, RGBA16ToABGR32, 1, width, height, _fullAlpha, y0);
		else
			bCopy = _copyPixelsFromRdram<u32>(src, address, m_vecAddress, pDst, RGBA32ToABGR32, 0, width, height, _fullAlpha, y0);
	}

	//Convert integer format to float
	if (fbTexFormats.colorType == datatype::FLOAT) {
		f32* floatData = reinterpret_cast<f32*>(m_pbuf);
		u8* byteData = dstData.get();
		const u32 widthPixels = width*4;
		for (unsigned int heightIndex = 0; heightIndex < height; ++heightIndex) {
			for (unsigned int widthIndex = 0; widthIndex < widthPixels; ++widthIndex) {
				u8& src = *(byteData + heightIndex*widthPixels + widthIndex);
				float& dst = *(floatData + heightIndex*widthPixels + widthIndex);
				dst = src/255.0f;
			}
		}
	}

	if (!FBInfo::fbInfo.isSupported()) {
		// RMG-K split mode: nothing is written to RDRAM
		if (bUseAlpha && config.frameBufferEmulation.copyToRDRAM == Config::ctDisable && !FBSplit_Private()) {
			u32 totalBytes = (width * height) << m_pCurBuffer->m_size >> 1;
			if (address + totalBytes > RDRAMSize + 1)
				totalBytes = RDRAMSize + 1 - address;
			memset(RDRAM + address, 0, totalBytes);
		}
	}

	if (!bCopy && !_force)
		return;

	const u32 cycleType = gDP.otherMode.cycleType;
	const u32 textureFilter = gDP.otherMode.textureFilter;
	gDP.otherMode.cycleType = G_CYC_COPY;
	if (_point)
		gDP.otherMode.textureFilter = G_TF_POINT;	// RMG-K diff-then-draw: native-size pixels (RT64 FbChangesDrawColorPS)
	CombinerInfo::get().setPolygonMode(DrawingState::TexRect);
	CombinerInfo::get().update();

	Context::UpdateTextureDataParams updateParams;
	updateParams.handle = m_pTexture->name;
	updateParams.textureUnitIndex = textureIndices::Tex[0];
	updateParams.width = width;
	updateParams.height = height;
	updateParams.format = fbTexFormats.colorFormat;
	updateParams.dataType = fbTexFormats.colorType;
	updateParams.data = m_pbuf;
	gfxContext.update2DTexture(updateParams);

	m_pTexture->scaleS = 1.0f / (float)m_pTexture->width;
	m_pTexture->scaleT = 1.0f / (float)m_pTexture->height;
	m_pTexture->shiftScaleS = 1.0f;
	m_pTexture->shiftScaleT = 1.0f;
	m_pTexture->offsetS = 0.0f;
	m_pTexture->offsetT = 0.0f;
	textureCache().activateTexture(0, m_pTexture);

	gDPTile tile0 = {0};
	gDPTile * pTile0 = gSP.textureTile[0];
	gSP.textureTile[0] = &tile0;

	gfxContext.enable(enable::BLEND, true);
	gfxContext.setBlending(blend::SRC_ALPHA, blend::ONE_MINUS_SRC_ALPHA);
	gfxContext.enable(enable::DEPTH_TEST, false);

	CombinerInfo::get().updateParameters();

	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, m_pCurBuffer->m_FBO);
	FBDrawn_Forget(m_pCurBuffer);

	gfxContext.enable(enable::SCISSOR_TEST, false);
	GraphicsDrawer::TexturedRectParams texRectParams((float)x0, (float)y0, (float)width, (float)(y0 + height),
										 1.0f, 1.0f, 0, 0,
										 false, true, false, m_pCurBuffer);
	dwnd().getDrawer().drawTexturedRect(texRectParams);
	gfxContext.enable(enable::SCISSOR_TEST, true);
	gDP.otherMode.cycleType = cycleType;
	gDP.otherMode.textureFilter = textureFilter;

	frameBufferList().setCurrentDrawBuffer();

	gSP.textureTile[0] = pTile0;

	gDP.changed |= CHANGED_RENDERMODE | CHANGED_COMBINE;

	// RMG-K byte compare (FBByteCmp.h): what came from RDRAM is the buffer's reference now
	FBBc_AbsorbCopy(m_pCurBuffer, address, (width * height) << m_pCurBuffer->m_size >> 1, m_vecAddress, _fullAlpha);
}

void RDRAMtoColorBuffer::copyFromRDRAM(u32 _address, bool _bCFB)
{
	if (m_pCurBuffer == nullptr) {
		if (_bCFB || (config.frameBufferEmulation.copyFromRDRAM != 0 && !FBInfo::fbInfo.isSupported()))
			m_pCurBuffer = frameBufferList().findBuffer(_address);
	} else {
		if (m_vecAddress.empty()) {
			m_pCurBuffer = nullptr;
			return;
		}
//		frameBufferList().setCurrent(m_pCurBuffer);
	}

	if (m_pCurBuffer == nullptr || m_pCurBuffer->m_size < G_IM_SIZ_16b)
		return;

	const u32 height = cutHeight(m_pCurBuffer->m_startAddress,
		m_pCurBuffer->m_startAddress == _address ?
			VI.real_height :
			VI_GetMaxBufferHeight(m_pCurBuffer->m_width), m_pCurBuffer->m_width << m_pCurBuffer->m_size >> 1);
	if (height == 0)
		return;

	if (!_fbsSkipGhostPages(height)) {
		reset();
		return;
	}

	_copyFromRDRAM(height, _bCFB);
}

// RMG-K split mode: RDRAM under the chip picture of a buffer that is gone, still equal to that buffer's
// reference, holds no picture (FBBc_Ghosts): RDRAM never got the chip's pixels. Only the other texels are
// taken; the buffer keeps its picture (black when new) under the rest
bool RDRAMtoColorBuffer::_fbsSkipGhostPages(u32 _height)
{
	if (!FBSplit_Active() || !m_vecAddress.empty() || m_pCurBuffer == nullptr)
		return true;
	const u32 pixelBytes = m_pCurBuffer->m_size == G_IM_SIZ_16b ? 2 : 4;
	const u32 start = m_pCurBuffer->m_startAddress;
	if (start >= RDRAMSize)
		return true;
	const u32 end = std::min(RDRAMSize, start + m_pCurBuffer->m_width * _height * pixelBytes - 1);
	// per texel: RDRAM equal to a gone buffer's reference there holds no picture (FBByteCmp.h)
	if (end < start || !FBBc_Ghosts(start, end + 1 - start, pixelBytes, m_vecAddress))
		return true;
	if (m_vecAddress.size() == (end + 1 - start) / pixelBytes) {
		m_vecAddress.clear();	// no ghost texel: the whole copy
		return true;
	}
	return !m_vecAddress.empty();
}

void RDRAMtoColorBuffer::copyFromRDRAM(FrameBuffer * _pBuffer)
{
	if (_pBuffer == nullptr)
		return;
	m_pCurBuffer = _pBuffer;
	const u32 height = cutHeight(m_pCurBuffer->m_startAddress,
		VI_GetMaxBufferHeight(m_pCurBuffer->m_width), m_pCurBuffer->m_width << m_pCurBuffer->m_size >> 1);
	// a new buffer starts with what RDRAM holds: not under a gone buffer's chip picture in split mode
	if (!_fbsSkipGhostPages(height)) {
		reset();
		return;
	}
	_copyFromRDRAM(height, true);
}

void RDRAMtoColorBuffer::copyCpuDraw(FrameBuffer * _pBuffer, const std::vector<u32> & _addresses)
{
	if (_pBuffer == nullptr || _pBuffer->m_size < G_IM_SIZ_16b || _addresses.empty())
		return;
	const u32 pixelBytes = _pBuffer->m_size == G_IM_SIZ_16b ? 2 : 4;
	const u32 height = cutHeight(_pBuffer->m_startAddress, VI_GetMaxBufferHeight(_pBuffer->m_width), _pBuffer->m_width * pixelBytes);
	if (height == 0)
		return;
	// sorted addresses of pixels inside the buffer's first height rows (_copyPixelsFromRdram stops at one past them)
	const u32 start = _pBuffer->m_startAddress;
	const u32 end = start + _pBuffer->m_width * height * pixelBytes;
	m_pCurBuffer = _pBuffer;
	m_vecAddress.clear();
	for (u32 a : _addresses)
		if (a >= start && a + pixelBytes <= end)
			m_vecAddress.push_back(a);
	// The VI's anti-aliasing (VI_STATUS AA mode 0 or 1) shows a 16-bit pixel the CPU wrote with coverage bit 0,
	// whose 4 neighbours all have full coverage, as what lies around it: it is not drawn, and the picture keeps the
	// RDP's pixel. In split mode a neighbour counts as partial only when the CPU wrote it with coverage bit 0 (in
	// this batch, or non-zero in RAM). Dr. Mario 64 writes 0x0000 at its capsules' corners to round them
	if (pixelBytes == 2 && _pBuffer->m_isMainBuffer && ((*REG.VI_STATUS >> 8) & 3) < 2) {
		const auto value = [&](u32 _a) {
			const u32 page = _a >> 12;
			const u8 * base = g_fbLockArmed != nullptr && page < g_fbLockPages && g_fbLockArmed[page] ? g_fbLockShadow : RDRAM;
			return *reinterpret_cast<const u16*>(base + _a);
		};
		static std::vector<u32> s_part;
		s_part.clear();
		for (u32 a : m_vecAddress)
			if ((value(a) & 1) == 0)
				s_part.push_back(a);
		if (!s_part.empty()) {
			std::sort(s_part.begin(), s_part.end());
			const s64 w = _pBuffer->m_width;
			const s64 n = w * height;
			const auto full = [&](s64 _idx) -> bool {
				if (_idx < 0 || _idx >= n)
					return true;
				const u32 a = start + ((static_cast<u32>(_idx) ^ 1) << 1);
				if (std::binary_search(s_part.begin(), s_part.end(), a))
					return false;
				const u16 v = value(a);
				return v == 0 || (v & 1) != 0;
			};
			size_t k = 0;
			static std::vector<u32> s_kept;
			s_kept.clear();
			for (u32 a : m_vecAddress) {
				if ((value(a) & 1) == 0) {
					const s64 idx = static_cast<s64>(((a - start) >> 1) ^ 1);
					const s64 x = idx % w;
					if ((x == 0 || full(idx - 1)) && (x + 1 == w || full(idx + 1)) && full(idx - w) && full(idx + w)) {
						s_kept.push_back(a);
						continue;
					}
				}
				m_vecAddress[k++] = a;
			}
			m_vecAddress.resize(k);
			// the picture keeps the RDP's pixel there, and RDRAM's bytes become the reference all the same, so the
			// pixel is not seen as changed at every check and load after
			if (!s_kept.empty())
				FBBc_AbsorbCopy(_pBuffer, 0, 0, s_kept, true);
		}
	}
	if (m_vecAddress.empty()) {
		reset();
		return;
	}
	// the rows the pixels lie in (sorted; a 16-bit pixel's place is its address ^ 2, within its row)
	const u32 stride = _pBuffer->m_width * pixelBytes;
	const u32 row0 = (m_vecAddress.front() - start) / stride;
	const u32 row1 = std::min(height - 1, (m_vecAddress.back() - start) / stride);
	_copyFromRDRAM(row1 + 1 - row0, true, FBBc_On(), row0, true);
}

void RDRAMtoColorBuffer::reset()
{
	m_pCurBuffer = nullptr;
	m_vecAddress.clear();
}
