#pragma once
#include <map>
#include <Combiner.h>
#include "glsl_CombinerProgramImpl.h"

namespace glsl {

	class CombinerProgramUniformFactory;

	// What a combiner program has in its text and the general program reads from uniforms.
	struct GeneralCombinerSettings
	{
		// Inputs A, B, C, D of (A - B) * C + D, by cycle.
		int color[2][4];
		int alpha[2][4];
		// The usual text has mix(B, A, C) instead: color 1, alpha 1, color 2, alpha 2.
		int mix[4];
		// Sign extension of the first color and alpha (1: used as C, 2: used as A, B or D), number of color and alpha stages.
		int stages[4];
		// Texture 0 and 1 read, texture 0 and 1 filtered (YUV conversion otherwise).
		int textures[4];
		int light;

		void setStages(const Combiner & _color, const Combiner & _alpha);
	};

	// A program for all combiner settings of one kind. It draws until the program made for a setting is ready.
	class GeneralCombinerProgram
	{
	public:
		GeneralCombinerProgram(GLuint _program, bool _fromStorage);
		~GeneralCombinerProgram();

		GeneralCombinerProgram(const GeneralCombinerProgram &) = delete;
		GeneralCombinerProgram & operator=(const GeneralCombinerProgram &) = delete;

		// Waits for the program when it is not complete.
		bool isValid();
		bool isFromStorage() const { return m_fromStorage; }
		GLuint getProgram() const { return m_program; }

		// The program must be in use.
		void update(const GeneralCombinerSettings & _settings,
			const CombinerInputs & _inputs,
			const CombinerKey & _key,
			CombinerProgramUniformFactory & _uniformFactory,
			bool _force);

	private:
		class USettings;

		enum class State { Unknown, Valid, Failed };

		GLuint m_program;
		bool m_fromStorage;
		State m_state = State::Unknown;
		std::unique_ptr<USettings> m_settings;
		// The groups depend on the textures read and on the light.
		std::map<int, UniformGroups> m_uniforms;
		int m_lastUniforms = -1;
	};

}
