#pragma once
#include <functional>
#include <memory>
#include <vector>
#include <Graphics/CombinerProgram.h>
#include <Graphics/ObjectHandle.h>
#include <Graphics/OpenGLContext/GLFunctions.h>
#include "glsl_CombinerInputs.h"

namespace opengl {
	class CachedUseProgram;
}

namespace glsl {

	class UniformGroup {
	public:
		virtual ~UniformGroup() {}
		virtual void update(bool _force) = 0;
	};

	typedef std::vector< std::unique_ptr<UniformGroup> > UniformGroups;

	class CombinerProgramBuilder;
	class CombinerProgramUniformFactory;
	class GeneralCombinerProgram;
	struct GeneralCombinerSettings;

	class CombinerProgramImpl : public graphics::CombinerProgram
	{
	public:
		CombinerProgramImpl(const CombinerKey & _key,
			GLuint _program,
			opengl::CachedUseProgram * _useProgram,
			const CombinerInputs & _inputs,
			UniformGroups && _uniforms);
		// The program is built later, _general draws until it is complete.
		CombinerProgramImpl(const CombinerKey & _key,
			std::function<GLuint()> _start,
			opengl::CachedUseProgram * _useProgram,
			const CombinerInputs & _inputs,
			CombinerProgramBuilder * _builder,
			CombinerProgramUniformFactory * _uniformFactory,
			std::shared_ptr<GeneralCombinerProgram> _general,
			const GeneralCombinerSettings & _settings);
		~CombinerProgramImpl();

		void activate() override;
		void update(bool _force) override;
		const CombinerKey & getKey() const override;

		bool usesTexture() const override;
		bool usesTile(u32 _t) const override;
		bool usesShade() const override;
		bool usesLOD() const override;
		bool usesHwLighting() const override;

		bool getBinaryForm(std::vector<char> & _buffer) override;

		// True until the program is built.
		bool isPending() const { return m_pending; }
		bool isStarted() const { return !m_start; }
		// Hands the program to the driver.
		void start();
		// True when finish() does not have to wait.
		bool isComplete() const;
		void finish();

	private:

		bool m_bNeedUpdate;
		CombinerKey m_key;
		graphics::ObjectHandle m_program;
		opengl::CachedUseProgram * m_useProgram;
		CombinerInputs m_inputs;
		UniformGroups m_uniforms;

		bool m_pending = false;
		bool m_failed = false;
		std::function<GLuint()> m_start;
		CombinerProgramBuilder * m_builder = nullptr;
		CombinerProgramUniformFactory * m_uniformFactory = nullptr;
		// Set while the general program draws.
		std::shared_ptr<GeneralCombinerProgram> m_general;
		std::unique_ptr<GeneralCombinerSettings> m_generalSettings;
	};

}
