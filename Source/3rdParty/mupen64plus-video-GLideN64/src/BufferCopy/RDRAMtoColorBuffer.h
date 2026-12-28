#ifndef RDRAMtoColorBuffer_H
#define RDRAMtoColorBuffer_H

#include <vector>
#include <memory>
#include <Graphics/ObjectHandle.h>
#include <FrameBuffer.h>

struct CachedTexture;
struct FrameBuffer;

class RDRAMtoColorBuffer
{
public:
	void init();
	void destroy();

	void addAddress(u32 _address, u32 _size);

	void copyFromRDRAM(u32 _address, bool _bCFB);
	void copyFromRDRAM(FrameBuffer * _pBuffer);
	// RMG-K diff-then-draw (FBByteCmp.h) and lockstep draw records: the pixels at _addresses (sorted RDRAM
	// addresses, one per pixel) from RDRAM over _pBuffer, opaque, point-sampled at native-pixel size; only the rows
	// they lie in are uploaded and drawn (no RDRAM write)
	void copyCpuDraw(FrameBuffer * _pBuffer, const std::vector<u32> & _addresses);

	static RDRAMtoColorBuffer & get();

private:
	RDRAMtoColorBuffer();
	RDRAMtoColorBuffer(const RDRAMtoColorBuffer &) = delete;

	// _force (RMG-K byte compare): upload also when every pixel is 0 (an erase to black is a change too)
	// _y0 (listed pixels only): the rows _y0 .. _y0 + _height - 1; _point: point-sampled (diff-then-draw)
	void _copyFromRDRAM(u32 _height, bool _fullAlpha, bool _force = false, u32 _y0 = 0, bool _point = false);
	// RMG-K split mode: false when every page of m_pCurBuffer's first _height rows is a ghost page (nothing to copy)
	bool _fbsSkipGhostPages(u32 _height);
	void reset();

	class Cleaner
	{
	public:
		Cleaner(RDRAMtoColorBuffer * _p) : m_p(_p), m_pCurrentBuffer(frameBufferList().getCurrent()) {}
		~Cleaner()
		{
			m_p->reset();
			frameBufferList().setCurrent(m_pCurrentBuffer);
		}
	private:
		RDRAMtoColorBuffer * m_p;
		FrameBuffer * m_pCurrentBuffer;
	};

	FrameBuffer * m_pCurBuffer;
	CachedTexture * m_pTexture;
	std::vector<u32> m_vecAddress;
	u8* m_pbuf;
};

#endif // RDRAMtoColorBuffer_H
