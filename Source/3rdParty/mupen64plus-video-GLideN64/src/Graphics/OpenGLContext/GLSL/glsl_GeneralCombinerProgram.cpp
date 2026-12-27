#include <Log.h>
#include <Graphics/Parameters.h>
#include "glsl_Utils.h"
#include "glsl_GeneralCombinerProgram.h"
#include "glsl_CombinerProgramUniformFactoryCommon.h"

using namespace glsl;

/*---------------GeneralCombinerSettings-------------*/

static
void _setStage(const CombinerStage & _stage, int * _inputs, int & _mix)
{
	_inputs[0] = G_GCI_ZERO;
	_inputs[1] = G_GCI_ZERO;
	_inputs[2] = G_GCI_ONE;
	_inputs[3] = G_GCI_ZERO;
	_mix = 0;
	for (u32 i = 0; i < _stage.numOps; ++i) {
		const CombinerOp & op = _stage.op[i];
		switch (op.op) {
		case LOAD:
			_inputs[0] = op.param1;
			break;
		case SUB:
			_inputs[1] = op.param1;
			break;
		case MUL:
			_inputs[2] = op.param1;
			break;
		case ADD:
			_inputs[3] = op.param1;
			break;
		case INTER:
			_inputs[0] = op.param1;
			_inputs[1] = op.param2;
			_inputs[2] = op.param3;
			_mix = 1;
			break;
		}
	}
}

void GeneralCombinerSettings::setStages(const Combiner & _color, const Combiner & _alpha)
{
	// A missing second stage is not read by the program.
	_setStage(_color.stage[0], color[0], mix[0]);
	_setStage(_alpha.stage[0], alpha[0], mix[1]);
	_setStage(_color.stage[_color.numStages - 1], color[1], mix[2]);
	_setStage(_alpha.stage[_alpha.numStages - 1], alpha[1], mix[3]);
	stages[2] = _color.numStages;
	stages[3] = _alpha.numStages;
}

/*---------------GeneralCombinerProgram-------------*/

class GeneralCombinerProgram::USettings
{
public:
	explicit USettings(GLuint _program)
	{
		LocateUniform(uGeneralColor1);
		LocateUniform(uGeneralColor2);
		LocateUniform(uGeneralAlpha1);
		LocateUniform(uGeneralAlpha2);
		LocateUniform(uGeneralMix);
		LocateUniform(uGeneralStages);
		LocateUniform(uGeneralTextures);
		LocateUniform(uGeneralLight);
		LocateUniform(uTex0);
		LocateUniform(uTex1);
		LocateUniform(uMSTex0);
		LocateUniform(uMSTex1);
	}

	void update(const GeneralCombinerSettings & _settings, bool _force)
	{
		_set(uGeneralColor1, _settings.color[0], _force);
		_set(uGeneralColor2, _settings.color[1], _force);
		_set(uGeneralAlpha1, _settings.alpha[0], _force);
		_set(uGeneralAlpha2, _settings.alpha[1], _force);
		_set(uGeneralMix, _settings.mix, _force);
		_set(uGeneralStages, _settings.stages, _force);
		_set(uGeneralTextures, _settings.textures, _force);
		uGeneralLight.set(_settings.light, _force);
		// The program has these samplers also when the setting reads no texture.
		// Samplers of different types must not share a texture unit.
		uTex0.set(0, _force);
		uTex1.set(1, _force);
		uMSTex0.set(int(graphics::textureIndices::MSTex[0]), _force);
		uMSTex1.set(int(graphics::textureIndices::MSTex[1]), _force);
	}

private:
	static void _set(i4Uniform & _uniform, const int * _val, bool _force)
	{
		_uniform.set(_val[0], _val[1], _val[2], _val[3], _force);
	}

	i4Uniform uGeneralColor1;
	i4Uniform uGeneralColor2;
	i4Uniform uGeneralAlpha1;
	i4Uniform uGeneralAlpha2;
	i4Uniform uGeneralMix;
	i4Uniform uGeneralStages;
	i4Uniform uGeneralTextures;
	iUniform uGeneralLight;
	iUniform uTex0;
	iUniform uTex1;
	iUniform uMSTex0;
	iUniform uMSTex1;
};

GeneralCombinerProgram::GeneralCombinerProgram(GLuint _program, bool _fromStorage)
: m_program(_program)
, m_fromStorage(_fromStorage)
{
}

GeneralCombinerProgram::~GeneralCombinerProgram()
{
	glDeleteProgram(m_program);
}

bool GeneralCombinerProgram::isValid()
{
	if (m_state == State::Unknown) {
		m_state = Utils::checkProgramLinkStatus(m_program, true) ? State::Valid : State::Failed;
		if (m_state == State::Valid)
			m_settings.reset(new USettings(m_program));
	}
	return m_state == State::Valid;
}

void GeneralCombinerProgram::update(const GeneralCombinerSettings & _settings,
	const CombinerInputs & _inputs,
	const CombinerKey & _key,
	CombinerProgramUniformFactory & _uniformFactory,
	bool _force)
{
	const int index = _settings.textures[0] | (_settings.textures[1] << 1) | (_settings.light << 2) |
		(_inputs.usesTexture() ? 8 : 0);
	auto iter = m_uniforms.find(index);
	if (iter == m_uniforms.end()) {
		iter = m_uniforms.emplace(index, UniformGroups()).first;
		_uniformFactory.buildUniforms(m_program, _inputs, _key, iter->second);
	}
	m_settings->update(_settings, _force);
	// The sets of groups share the program, so a group can't know which value was set last.
	for (auto & group : iter->second)
		group->update(true);
}
