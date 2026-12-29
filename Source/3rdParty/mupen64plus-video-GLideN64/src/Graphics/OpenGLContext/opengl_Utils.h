#pragma once

#include "opengl_GLInfo.h"

namespace opengl {

	struct Utils
	{
		static bool isExtensionSupported(const opengl::GLInfo & _glinfo, const char * extension);
		static bool isEGLExtensionSupported(const char * extension);
		static bool isGLError();
		static bool isFramebufferError();
	};

	// Names for new objects, fetched many at a time. A driver that works on a thread of its own has to finish
	// all calls made so far before glGen* can return a name.
	class NameBatch
	{
	public:
		template <typename Gen>
		GLuint next(Gen _gen)
		{
			if (m_next == Count) {
				_gen(Count, m_names);
				m_next = 0;
			}
			return m_names[m_next++];
		}

		// deletes the names nobody asked for
		template <typename Delete>
		void clear(Delete _delete)
		{
			if (m_next < Count)
				_delete(Count - m_next, m_names + m_next);
			m_next = Count;
		}

	private:
		static constexpr GLsizei Count = 256;
		GLuint m_names[Count] = {};
		GLsizei m_next = Count;
	};

}
