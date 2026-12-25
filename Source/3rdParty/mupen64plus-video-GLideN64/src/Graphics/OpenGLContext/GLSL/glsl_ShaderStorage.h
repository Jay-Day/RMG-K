#pragma once
#include <iosfwd>
#include <Graphics/OpenGLContext/opengl_GLInfo.h>
#include "glsl_CombinerProgramBuilder.h"

namespace opengl {
	class CachedUseProgram;
}

namespace glsl {

	class ShaderStorage
	{
	public:
		ShaderStorage(const opengl::GLInfo & _glinfo, opengl::CachedUseProgram * _useProgram);

		bool saveShadersStorage(const graphics::Combiners & _combiners) const;

		bool loadShadersStorage(graphics::Combiners & _combiners);

		// The general programs are the same for all games and have a file of their own.
		void saveGeneralPrograms(CombinerProgramBuilder::GeneralPrograms & _programs) const;

		void loadGeneralPrograms(CombinerProgramBuilder::GeneralPrograms & _programs) const;

	private:
		void _writeHeader(std::ostream & _os) const;
		bool _readHeader(std::istream & _is) const;
		bool _saveCombinerKeys(const graphics::Combiners & _combiners) const;
		bool _loadFromCombinerKeys(graphics::Combiners & _combiners);

		const u32 m_formatVersion = 0x3BU;
		const u32 m_keysFormatVersion = 0x05;
		const opengl::GLInfo & m_glinfo;
		opengl::CachedUseProgram * m_useProgram;
	};

}
