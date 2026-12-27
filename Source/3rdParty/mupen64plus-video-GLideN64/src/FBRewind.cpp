// RMG-K: pictures before a frame's first draw, see FBRewind.h.

#include <algorithm>
#include <list>
#include <vector>
#include "FBRewind.h"
#include "Config.h"
#include "DepthBuffer.h"
#include "DisplayWindow.h"
#include "FBDrawnRead.h"
#include "FrameBuffer.h"
#include "FrameBufferSplit.h"
#include "GraphicsDrawer.h"
#include "Log.h"
#include "Textures.h"
#include "gDP.h"
#include <Graphics/Context.h>
#include <Graphics/Parameters.h>

using namespace graphics;

namespace {

struct Picture {
	CachedTexture * pTexture = nullptr;		// colour, or depth; none for a buffer that did not exist
	CachedTexture * pBase = nullptr;		// depth: a colour attachment for the framebuffer
	ObjectHandle fbo;
	bool isDepth = false;
	u32 colorKind = 0;						// colour: monochrome or not
	// what it holds
	u32 id = 0;								// FrameBuffer::m_lmId, or the depth buffer's address
	int frame = -1;							// kept before this frame's first draw
	int last = -1;							// the last frame that drew into it before
	bool lost = false, fromClear = false;
	u32 size = 0, height = 0, endAddress = 0;
	u16 texFormat = 0, texSize = 0, texHeight = 0;	// of the buffer's texture; pTexture may have fewer rows
	size_t bytes = 0;						// of its textures
	std::vector<u8> ref;					// the byte compare's reference (FBByteCmp.h)
	std::vector<u32> dma;
	u32 refStride = 0;
	bool dmaAny = false;

	~Picture()
	{
		gfxContext.deleteFramebuffer(fbo);
		textureCache().removeFrameBufferTexture(pTexture);
		textureCache().removeFrameBufferTexture(pBase);
	}
};

std::list<Picture> s_kept;
std::list<Picture> s_free;
const size_t kMaxBytes = 256u << 20, kMostBytes = 384u << 20;
const size_t kPictures = 10;
const int kFreeFrames = 60;		// a texture no picture needed for that long goes
size_t s_maxBytes = kMaxBytes;	// less when the GPU ran out of memory
bool s_noRoom = false;			// it did
size_t s_bytes = 0;		// of both lists
int s_gone = -1;		// the last frame with a picture there was no room for

void _attach(ObjectHandle _fbo, BufferAttachmentParam _attachment, const CachedTexture * _pTexture)
{
	Context::FrameBufferRenderTarget target;
	target.bufferHandle = _fbo;
	target.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
	target.attachment = _attachment;
	target.textureTarget = textureTarget::TEXTURE_2D;
	target.textureHandle = _pTexture->name;
	gfxContext.addFrameBufferRenderTarget(target);
}

CachedTexture * _newColor(u16 _width, u16 _height, bool _mono)
{
	const FramebufferTextureFormats & formats = gfxContext.getFramebufferTextureFormats();
	CachedTexture * p = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
	p->width = _width;
	p->height = _height;
	Context::InitTextureParams params;
	params.handle = p->name;
	params.textureUnitIndex = textureIndices::Tex[0];
	params.width = _width;
	params.height = _height;
	params.internalFormat = _mono ? formats.monochromeInternalFormat : formats.colorInternalFormat;
	params.format = _mono ? formats.monochromeFormat : formats.colorFormat;
	params.dataType = _mono ? formats.monochromeType : formats.colorType;
	gfxContext.init2DTexture(params);
	return p;
}

void _blit(ObjectHandle _from, ObjectHandle _to, const CachedTexture * _pSize, Parameter _mask)
{
	GraphicsDrawer & drawer = dwnd().getDrawer();
	if (drawer.isTexrectDrawerMode())
		drawer.flush();
	Context::BlitFramebuffersParams p;
	p.readBuffer = _from;
	p.drawBuffer = _to;
	p.srcX0 = p.srcY0 = p.dstX0 = p.dstY0 = 0;
	p.srcX1 = p.dstX1 = _pSize->width;
	p.srcY1 = p.dstY1 = _pSize->height;
	p.mask = _mask;
	p.filter = textureParameters::FILTER_NEAREST;
	gfxContext.blitFramebuffers(p);
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
	frameBufferList().setCurrentDrawBuffer();
}

// done with a kept picture: its texture is used again
std::list<Picture>::iterator _release(std::list<Picture>::iterator _it)
{
	if (_it->pTexture == nullptr)
		return s_kept.erase(_it);
	const auto next = std::next(_it);
	s_free.splice(s_free.end(), s_kept, _it);
	return next;
}

// An unused picture of this size, else a new one. When there is no room the oldest kept ones go, and frames up to
// s_gone can't start from their own pictures any more; without any room there is none (nullptr).
Picture * _take(u16 _width, u16 _height, const FrameBuffer * _pUser, bool _depth, u32 _colorKind, int _frame)
{
	const size_t bytes = static_cast<size_t>(_width) * _height * (_depth ? 8 : 4);
	if (!s_noRoom)
		s_maxBytes = std::max(s_maxBytes, std::min(kPictures * bytes, kMostBytes));
	while (true) {
		for (auto it = s_free.begin(); it != s_free.end(); ++it) {
			if (it->isDepth == _depth && it->colorKind == _colorKind && it->pTexture->width == _width &&
				it->pTexture->height == _height) {
				s_kept.splice(s_kept.end(), s_free, it);
				return &s_kept.back();
			}
		}
		if (s_bytes + bytes <= s_maxBytes)
			break;
		if (!s_free.empty()) {
			s_bytes -= s_free.front().bytes;
			s_free.pop_front();
			continue;
		}
		static bool s_logged = false;
		if (!s_logged)
			LOG(LOG_WARNING, "No room for more kept pictures: %u MB", static_cast<u32>(s_bytes >> 20));
		s_logged = true;
		const auto oldest = std::find_if(s_kept.begin(), s_kept.end(), [](const Picture & _p) { return _p.pTexture != nullptr; });
		if (oldest == s_kept.end()) {
			s_gone = _frame;
			return nullptr;
		}
		s_gone = std::max(s_gone, oldest->frame);
		for (auto it = oldest; it != s_kept.end();)
			it = it->pTexture != nullptr && it->frame <= s_gone ? _release(it) : std::next(it);
	}
	s_kept.emplace_back();
	Picture & p = s_kept.back();
	p.isDepth = _depth;
	p.colorKind = _colorKind;
	p.bytes = bytes;
	p.fbo = gfxContext.createFramebuffer();
	if (_depth) {
		p.pTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
		DepthBuffer::_initDepthBufferTexture(_pUser, p.pTexture, false);
		p.pBase = _newColor(_width, _height, true);
		_attach(p.fbo, bufferAttachment::COLOR_ATTACHMENT0, p.pBase);
		_attach(p.fbo, bufferAttachment::DEPTH_ATTACHMENT, p.pTexture);
	} else {
		p.pTexture = _newColor(_width, _height, _colorKind == 0);
		_attach(p.fbo, bufferAttachment::COLOR_ATTACHMENT0, p.pTexture);
	}
	const bool complete = gfxContext.isFramebufferComplete(p.fbo);
	if (complete)
		s_bytes += bytes;
	else {
		// the GPU has no room for more than there is now
		s_kept.pop_back();
		s_maxBytes = s_bytes;
		s_noRoom = true;
		s_gone = _frame;
	}
	frameBufferList().setCurrentDrawBuffer();
	// the new texture was bound to unit 0
	textureCache().activateDummyCurrent(0);
	gDP.changed |= CHANGED_TMEM;
	return complete ? &p : nullptr;
}

bool _on()
{
	return config.video.multisampling == 0 && Context::BlitFramebuffer;
}

// the rows of its texture that hold something: a buffer is made as high as the screen, but a small picture has a few
u16 _rows(const FrameBuffer & _b)
{
	if (FBSplit_IsMain(_b.m_startAddress, _b.m_width, _b.m_size))
		return _b.m_pTexture->height;
	const float rows = ((_b.m_height + 15) & ~15U) * _b.m_scale;	// (a few sizes only, to use the textures again)
	return rows < _b.m_pTexture->height ? static_cast<u16>(rows) : _b.m_pTexture->height;
}

} // namespace

void FBRewind_Keep(FrameBuffer & _b, int _frame, bool _new)
{
	if (!_on() || _b.m_pTexture == nullptr)
		return;
	if (_new && !FBSplit_IsMain(_b.m_startAddress, _b.m_width, _b.m_size)) {
		s_kept.emplace_back();
		s_kept.back().id = _b.m_lmId;
		s_kept.back().frame = _frame;
		return;
	}
	Picture * p = _take(_b.m_pTexture->width, _rows(_b), nullptr, false, _b.m_fbsAllocSize > G_IM_SIZ_8b ? 1 : 0, _frame);
	if (p == nullptr)
		return;
	p->id = _b.m_lmId;
	p->frame = _frame;
	p->last = _b.m_fbsFrame;
	p->lost = _b.m_fbsLost;
	p->size = _b.m_size;
	p->height = _b.m_height;
	p->endAddress = _b.m_endAddress;
	p->texFormat = static_cast<u16>(_b.m_pTexture->format);
	p->texSize = static_cast<u16>(_b.m_pTexture->size);
	p->texHeight = _b.m_pTexture->height;
	p->ref = _b.m_bcRef;
	p->dma = _b.m_bcDma;
	p->dmaAny = _b.m_bcDmaAny;
	p->refStride = _b.m_bcStride;
	_blit(_b.m_FBO, p->fbo, p->pTexture, blitMask::COLOR_BUFFER);
}

void FBRewind_KeepDepth(DepthBuffer & _d, const FrameBuffer & _user, int _frame, bool _clear)
{
	const int last = _d.m_fbsFrame;
	const bool fromClear = _d.m_fbsFromClear;
	_d.m_fbsFrame = _frame;
	_d.m_fbsFromClear = _clear;
	// a depth that is cleared before every use holds nothing a later frame needs
	if (!_on() || (_clear && fromClear) || _d.m_pDepthBufferTexture == nullptr || _user.m_pDepthBuffer != &_d ||
		_user.m_pTexture == nullptr || config.frameBufferEmulation.N64DepthCompare != Config::dcDisable ||
		_d.m_pDepthBufferTexture->width != _user.m_pTexture->width || _d.m_pDepthBufferTexture->height != _user.m_pTexture->height)
		return;
	Picture * p = _take(_d.m_pDepthBufferTexture->width, _d.m_pDepthBufferTexture->height, &_user, true, 0, _frame);
	if (p == nullptr)
		return;
	p->id = _d.m_address;
	p->frame = _frame;
	p->last = last;
	p->fromClear = fromClear;
	_blit(_user.m_FBO, p->fbo, p->pTexture, blitMask::DEPTH_BUFFER);
}

int FBRewind_Restore(int _frame)
{
	const int first = std::max(_frame, s_gone + 1);
	// newest first, so the oldest one of a buffer stays
	for (auto it = s_kept.end(); it != s_kept.begin();) {
		--it;
		if (it->frame < _frame)
			break;
		Picture & p = *it;
		bool older = false;
		for (const Picture & o : s_kept) {
			if (&o == &p)
				break;
			older = older || (o.frame >= (o.pTexture != nullptr ? first : _frame) && o.isDepth == p.isDepth && o.id == p.id);
		}
		if (older || (p.pTexture != nullptr && p.frame < first)) {
			// an older one is to follow, or not all of its frame are there
		} else if (p.pTexture == nullptr) {
			frameBufferList().fbsRemoveUnmade(p.id);
		} else if (p.isDepth) {
			DepthBuffer * d = depthBufferList().findBuffer(p.id);
			if (d != nullptr && d->m_pDepthBufferTexture != nullptr && d->m_pDepthBufferTexture->width == p.pTexture->width &&
				d->m_pDepthBufferTexture->height == p.pTexture->height) {
				// through a framebuffer of its own: the colour buffer it was attached to may be gone
				ObjectHandle fbo = gfxContext.createFramebuffer();
				_attach(fbo, bufferAttachment::COLOR_ATTACHMENT0, p.pBase);
				_attach(fbo, bufferAttachment::DEPTH_ATTACHMENT, d->m_pDepthBufferTexture);
				_blit(p.fbo, fbo, p.pTexture, blitMask::DEPTH_BUFFER);
				gfxContext.deleteFramebuffer(fbo);
				d->m_fbsFrame = p.last;
				d->m_fbsFromClear = p.fromClear;
				d->m_copied = d->m_resolved = false;
			}
		} else {
			FrameBuffer * b = frameBufferList().findById(p.id);
			if (b != nullptr && b->m_pTexture != nullptr && b->m_pTexture->width == p.pTexture->width &&
				b->m_pTexture->height == p.texHeight) {
				FBDrawn_Forget(b);
				_blit(p.fbo, b->m_FBO, p.pTexture, blitMask::COLOR_BUFFER);
				b->m_size = p.size;
				b->m_height = p.height;
				b->m_endAddress = p.endAddress;
				b->m_pTexture->format = p.texFormat;
				b->m_pTexture->size = p.texSize;
				b->m_copied = b->m_resolved = false;
				b->m_fbsFrame = p.last;
				b->m_fbsLost = p.lost;
				b->m_fbsKeptFrame = -1;
				if (!b->m_bcRef.empty() && b->m_bcRef.size() == p.ref.size()) {
					b->m_bcRef = p.ref;
					b->m_bcDma = p.dma;
					b->m_bcDmaAny = p.dmaAny;
					b->m_bcStride = p.refStride;
					b->m_bcCheckStamp = 0;
				}
			}
		}
		it = _release(it);
	}
	return first;
}

void FBRewind_Trim(int _oldest)
{
	while (!s_kept.empty() && s_kept.front().frame < _oldest)
		_release(s_kept.begin());
	while (!s_free.empty() && s_free.front().frame < _oldest - kFreeFrames) {
		s_bytes -= s_free.front().bytes;
		s_free.pop_front();
	}
}

void FBRewind_Clear()
{
	s_kept.clear();
	s_free.clear();
	s_bytes = 0;
	s_maxBytes = kMaxBytes;
	s_noRoom = false;
	s_gone = -1;
}
