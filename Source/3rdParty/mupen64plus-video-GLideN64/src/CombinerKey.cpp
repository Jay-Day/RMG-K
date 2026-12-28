#include "Combiner.h"
#include "CombinerKey.h"
#include "FrameBufferSplit.h"
#include "gSP.h"


/*---------------CombinerKey-------------*/

// RMG-K destination fetch (FBLoadMap_DstFetch): the texture rectangle being drawn reads the pixels it covers
static
bool _readsOwnPixels()
{
	return (gSP.textureTile[0] != nullptr && gSP.textureTile[0]->dstFetch != 0) ||
		(gSP.textureTile[1] != nullptr && gSP.textureTile[1]->dstFetch != 0);
}

// RMG-K Enhanced frame buffer: noise is drawn per rendered pixel, as RT64 does, so upscaled noise effects (Paper Mario's
// Star Spirit dissolves) are fine-grained rather than native-size blocks. Plain GLideN64 keeps one value per native pixel
static
bool _drawsPixelNoise(const gDPCombine & _combine)
{
	if (!FBSplit_Enabled() || gDP.otherMode.cycleType > G_CYC_2CYCLE)
		return false;
	return gDP.otherMode.alphaCompare == G_AC_DITHER || _combine.saRGB1 == G_CCMUX_NOISE ||
		(gDP.otherMode.cycleType == G_CYC_2CYCLE && _combine.saRGB0 == G_CCMUX_NOISE);
}

CombinerKey::CombinerKey(u64 _mux, bool _setModeBits)
{
	m_key.mux = _mux;
	if (!_setModeBits)
		return;

	// High byte of muxs0 is zero. We can use it for addtional combiner flags:
	// [0 - 0] polygon type: 0 - triangle, 1 - rect
	// [1 - 2] cycle type
	// [3 - 3] bi_lerp1
	// [4 - 4] bi_lerp0
	// [5 - 5] is HWL supported
	// [6 - 6] reads its own pixels (RMG-K)
	// [7 - 7] noise per rendered pixel (RMG-K)
	u32 flags = CombinerInfo::get().isRectMode() ? 1U : 0U;
	const u32 cycleType = gDP.otherMode.cycleType;
	const u32 bilerp = (gDP.otherMode.h >> 10) & 3;
	const u32 isHWLSupported = static_cast<u32>(GBI.isHWLSupported());
	flags |= (cycleType << 1);
	flags |= (bilerp << 3);
	flags |= (isHWLSupported << 5);
	if (_readsOwnPixels())
		flags |= 1U << 6;
	if (_drawsPixelNoise(m_key))
		flags |= 1U << 7;

	m_key.muxs0 |= (flags << 24);
}

CombinerKey::CombinerKey(const CombinerKey & _other)
{
	m_key.mux = _other.m_key.mux;
}

void CombinerKey::operator=(u64 _mux)
{
	m_key.mux = _mux;
}

void CombinerKey::operator=(const CombinerKey & _other)
{
	m_key.mux = _other.m_key.mux;
}

bool CombinerKey::operator==(const CombinerKey & _other) const
{
	return m_key.mux == _other.m_key.mux;
}

bool CombinerKey::operator<(const CombinerKey & _other) const
{
	return m_key.mux < _other.m_key.mux;
}

u32 CombinerKey::getCycleType() const
{
	return (m_key.muxs0 >> 25) & 3;
}

u32 CombinerKey::getBilerp() const
{
	return (m_key.muxs0 >> 27) & 3;
}

bool CombinerKey::isRectKey() const
{
	return ((m_key.muxs0 >> 24) & 1) != 0;
}

bool CombinerKey::isHWLSupported() const
{
	return ((m_key.muxs0 >> 29) & 1) != 0;
}

bool CombinerKey::isOwnPixelsKey() const
{
	return ((m_key.muxs0 >> 30) & 1) != 0;
}

bool CombinerKey::isPixelNoiseKey() const
{
	return ((m_key.muxs0 >> 31) & 1) != 0;
}

void CombinerKey::read(std::istream & _is)
{
	_is.read(reinterpret_cast<char*>(&m_key.mux), sizeof(m_key.mux));
}

const CombinerKey & CombinerKey::getEmpty()
{
	static CombinerKey emptyKey;
	return emptyKey;
}
