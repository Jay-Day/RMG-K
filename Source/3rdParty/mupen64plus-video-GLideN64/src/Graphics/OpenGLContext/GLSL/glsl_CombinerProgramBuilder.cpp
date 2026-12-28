#include <iomanip> // for setprecision
#include <assert.h>
#include <Log.h>
#include <Config.h>
#include "glsl_Utils.h"
#include "glsl_CombinerInputs.h"
#include "glsl_CombinerProgramImpl.h"
#include "glsl_GeneralCombinerProgram.h"
#include "glsl_CombinerProgramBuilderAccurate.h"
#include "glsl_CombinerProgramUniformFactoryAccurate.h"
#include "GraphicsDrawer.h"

namespace glsl {

u32 CombinerProgramBuilder::s_cycleType = G_CYC_1CYCLE;
TextureConvert CombinerProgramBuilder::s_textureConvert;
bool CombinerProgramBuilder::s_ownPixels = false;
bool CombinerProgramBuilder::s_pixelNoise = false;

/*---------------_compileCombiner-------------*/

static
const char *ColorInput[] = {
	"combined_color.rgb",
	"readtex0.rgb",
	"readtex1.rgb",
	"uPrimColor.rgb",
	"vec_color.rgb",
	"uEnvColor.rgb",
	"uCenterColor.rgb",
	"uScaleColor.rgb",
	"combined_color.a",
	"vec3(readtex0.a)",
	"vec3(readtex1.a)",
	"vec3(uPrimColor.a)",
	"vec3(vec_color.a)",
	"vec3(uEnvColor.a)",
	"vec3(lod_frac)",
	"vec3(uPrimLod)",
	"vec3(0.5 + 0.5*snoise())",
	"vec3(uK4)",
	"vec3(uK5)",
	"vec3(1.0)",
	"vec3(0.0)",
	"vec3(0.5)"
};

static
const char *AlphaInput[] = {
	"combined_color.a",
	"readtex0.a",
	"readtex1.a",
	"uPrimColor.a",
	"vec_color.a",
	"uEnvColor.a",
	"uCenterColor.a",
	"uScaleColor.a",
	"combined_color.a",
	"readtex0.a",
	"readtex1.a",
	"uPrimColor.a",
	"vec_color.a",
	"uEnvColor.a",
	"lod_frac",
	"uPrimLod",
	"0.5 + 0.5*snoise()",
	"uK4",
	"uK5",
	"1.0",
	"0.0",
	"0.5"
};

inline
u32 correctFirstStageParam(u32 _param)
{
	switch (_param) {
	case G_GCI_TEXEL1:
		return G_GCI_TEXEL0;
	case G_GCI_TEXEL1_ALPHA:
		return G_GCI_TEXEL0_ALPHA;
	}
	return _param;
}

static
void _correctFirstStageParams(CombinerStage & _stage)
{
	for (u32 i = 0; i < _stage.numOps; ++i) {
		_stage.op[i].param1 = correctFirstStageParam(_stage.op[i].param1);
		_stage.op[i].param2 = correctFirstStageParam(_stage.op[i].param2);
		_stage.op[i].param3 = correctFirstStageParam(_stage.op[i].param3);
	}
}

inline
u32 correctFirstStageParam2Cyc(u32 _param)
{
	switch (_param) {
	case G_GCI_COMBINED:
		return G_GCI_HALF;
	}
	return _param;
}

static
void _correctFirstStageParams2Cyc(CombinerStage & _stage)
{
	for (u32 i = 0; i < _stage.numOps; ++i) {
		_stage.op[i].param1 = correctFirstStageParam2Cyc(_stage.op[i].param1);
		_stage.op[i].param2 = correctFirstStageParam2Cyc(_stage.op[i].param2);
		_stage.op[i].param3 = correctFirstStageParam2Cyc(_stage.op[i].param3);
	}
}

inline
u32 correctSecondStageParam(u32 _param)
{
	switch (_param) {
	case G_GCI_TEXEL0:
		return G_GCI_TEXEL1;
	case G_GCI_TEXEL1:
		return G_GCI_TEXEL0;
	case G_GCI_TEXEL0_ALPHA:
		return G_GCI_TEXEL1_ALPHA;
	case G_GCI_TEXEL1_ALPHA:
		return G_GCI_TEXEL0_ALPHA;
	}
	return _param;
}

static
void _correctSecondStageParams(CombinerStage & _stage) {
	for (u32 i = 0; i < _stage.numOps; ++i) {
		_stage.op[i].param1 = correctSecondStageParam(_stage.op[i].param1);
		_stage.op[i].param2 = correctSecondStageParam(_stage.op[i].param2);
		_stage.op[i].param3 = correctSecondStageParam(_stage.op[i].param3);
	}
}

static
CombinerInputs _compileCombiner(const CombinerStage & _stage, const char** _Input, std::stringstream & _strShader) {
	bool bBracketOpen = false;
	CombinerInputs inputs;
	for (u32 i = 0; i < _stage.numOps; ++i) {
		switch (_stage.op[i].op) {
		case LOAD:
			//			sprintf(buf, "(%s ", _Input[_stage.op[i].param1]);
			_strShader << "(" << _Input[_stage.op[i].param1] << " ";
			bBracketOpen = true;
			inputs.addInput(_stage.op[i].param1);
			break;
		case SUB:
			if (bBracketOpen) {
				//				sprintf(buf, "- %s)", _Input[_stage.op[i].param1]);
				_strShader << "- " << _Input[_stage.op[i].param1] << ")";
				bBracketOpen = false;
			}
			else
				//				sprintf(buf, "- %s", _Input[_stage.op[i].param1]);
				_strShader << "- " << _Input[_stage.op[i].param1];
			//			_strShader += buf;
			inputs.addInput(_stage.op[i].param1);
			break;
		case ADD:
			if (bBracketOpen) {
				//				sprintf(buf, "+ %s)", _Input[_stage.op[i].param1]);
				_strShader << "+ " << _Input[_stage.op[i].param1] << ")";
				bBracketOpen = false;
			}
			else
				//				sprintf(buf, "+ %s", _Input[_stage.op[i].param1]);
				_strShader << "+ " << _Input[_stage.op[i].param1];
			inputs.addInput(_stage.op[i].param1);
			break;
		case MUL:
			if (bBracketOpen) {
				//				sprintf(buf, ")*%s", _Input[_stage.op[i].param1]);
				_strShader << ")*" << _Input[_stage.op[i].param1];
				bBracketOpen = false;
			}
			else
				//				sprintf(buf, "*%s", _Input[_stage.op[i].param1]);
				_strShader << "*" << _Input[_stage.op[i].param1];
			inputs.addInput(_stage.op[i].param1);
			break;
		case INTER:
			//			sprintf(buf, "mix(%s, %s, %s)", _Input[_stage.op[0].param2], _Input[_stage.op[0].param1], _Input[_stage.op[0].param3]);
			_strShader << "mix(" <<
				_Input[_stage.op[0].param2] << "," <<
				_Input[_stage.op[0].param1] << "," <<
				_Input[_stage.op[0].param3] << ")";
			inputs.addInput(_stage.op[i].param1);
			inputs.addInput(_stage.op[i].param2);
			inputs.addInput(_stage.op[i].param3);
			break;

			//			default:
			//				assert(false);
		}
	}
	if (bBracketOpen)
		_strShader << ")";
	_strShader << ";" << std::endl;
	return inputs;
}

static
bool needClampColor() {
	return CombinerProgramBuilder::s_cycleType <= G_CYC_2CYCLE;
}

static
bool combinedColorC(const gDPCombine & _combine) {
	if (CombinerProgramBuilder::s_cycleType != G_CYC_2CYCLE)
		return false;
	return _combine.mRGB1 == G_CCMUX_COMBINED;
}

static
bool combinedAlphaC(const gDPCombine & _combine) {
	if (CombinerProgramBuilder::s_cycleType != G_CYC_2CYCLE)
		return false;
	return _combine.mA1 == G_ACMUX_COMBINED;
}

static
bool combinedColorABD(const gDPCombine & _combine) {
	if (CombinerProgramBuilder::s_cycleType != G_CYC_2CYCLE)
		return false;
	if (_combine.aRGB1 == G_CCMUX_COMBINED)
		return true;
	if (_combine.saRGB1 == G_CCMUX_COMBINED || _combine.sbRGB1 == G_CCMUX_COMBINED)
		return _combine.mRGB1 != G_CCMUX_0;
	return false;
}

static
bool combinedAlphaABD(const gDPCombine & _combine) {
	if (CombinerProgramBuilder::s_cycleType != G_CYC_2CYCLE)
		return false;
	if (_combine.aA1 == G_ACMUX_COMBINED)
		return true;
	if (_combine.saA1 == G_ACMUX_COMBINED || _combine.sbA1 == G_ACMUX_COMBINED)
		return _combine.mA1 != G_ACMUX_0;
	return false;
}

CombinerInputs CombinerProgramBuilder::compileCombiner(const CombinerKey & _key, Combiner & _color, Combiner & _alpha, std::string & _strShader)
{
	gDPCombine combine;
	combine.mux = _key.getMux();

	std::stringstream ssShader;

	if (CombinerProgramBuilder::s_cycleType != G_CYC_2CYCLE) {
		_correctFirstStageParams(_alpha.stage[0]);
		_correctFirstStageParams(_color.stage[0]);
	} else {
		_correctFirstStageParams2Cyc(_alpha.stage[0]);
		_correctFirstStageParams2Cyc(_color.stage[0]);
	}
	ssShader << "  alpha1 = ";
	CombinerInputs inputs = _compileCombiner(_alpha.stage[0], AlphaInput, ssShader);
	// Simulate N64 color sign-extend.
	if (combinedAlphaC(combine))
		_writeSignExtendAlphaC(ssShader);
	else if (combinedAlphaABD(combine))
		_writeSignExtendAlphaABD(ssShader);

	if (CombinerProgramBuilder::s_cycleType < G_CYC_FILL)
		_writeAlphaTest(ssShader);

	ssShader << "  color1 = ";
	inputs += _compileCombiner(_color.stage[0], ColorInput, ssShader);
	// Simulate N64 color sign-extend.
	if (combinedColorC(combine))
		_writeSignExtendColorC(ssShader);
	else if (combinedColorABD(combine))
		_writeSignExtendColorABD(ssShader);

	if (CombinerProgramBuilder::s_cycleType == G_CYC_2CYCLE) {

		ssShader << "  combined_color = vec4(color1, alpha1);" << std::endl;
		if (_alpha.numStages == 2) {
			ssShader << "  alpha2 = ";
			_correctSecondStageParams(_alpha.stage[1]);
			inputs += _compileCombiner(_alpha.stage[1], AlphaInput, ssShader);
		}
		else
			ssShader << "  alpha2 = alpha1;" << std::endl;

		ssShader << "  if (uCvgXAlpha != 0 && alpha2 < 0.125) discard;" << std::endl;

		if (_color.numStages == 2) {
			ssShader << "  color2 = ";
			_correctSecondStageParams(_color.stage[1]);
			inputs += _compileCombiner(_color.stage[1], ColorInput, ssShader);
		}
		else
			ssShader << "  color2 = color1;" << std::endl;

		ssShader << "  lowp vec4 cmbRes = vec4(color2, alpha2);" << std::endl;
	}
	else {
		if (CombinerProgramBuilder::s_cycleType < G_CYC_FILL)
			ssShader << "  if (uCvgXAlpha != 0 && alpha1 < 0.125) discard;" << std::endl;
		ssShader << "  lowp vec4 cmbRes = vec4(color1, alpha1);" << std::endl;
	}

	_writeCombinerResult(ssShader);

	_strShader = ssShader.str();
	return inputs;
}

void CombinerProgramBuilder::_writeCombinerResult(std::stringstream & ssShader) const
{
	// Simulate N64 color clamp.
	if (needClampColor())
		_writeClamp(ssShader);
	else
		ssShader << "  lowp vec4 clampedColor = clamp(cmbRes, 0.0, 1.0);" << std::endl;

	if (CombinerProgramBuilder::s_cycleType <= G_CYC_2CYCLE) {
		_writeCallDither(ssShader);

		ssShader << "if (uCvgXAlpha != 0) cvg *= clampedColor.a;" << std::endl;
		ssShader << "if (uAlphaCvgSel != 0) clampedColor.a = cvg; " << std::endl;
	}


	if (config.generalEmulation.enableLegacyBlending == 0) {
		if (CombinerProgramBuilder::s_cycleType <= G_CYC_2CYCLE) {
			_writeBlender1(ssShader);
			if (CombinerProgramBuilder::s_cycleType == G_CYC_2CYCLE)
				_writeBlender2(ssShader);
			_writeBlenderAlpha(ssShader);
		} else
			ssShader << "  fragColor = clampedColor;" << std::endl;

	}
	else {
		ssShader << "  fragColor = clampedColor;" << std::endl;
		_writeLegacyBlender(ssShader);
	}


	// SHOW COVERAGE HACK
	//	ssShader << "fragColor.rgb = vec3(cvg);" << std::endl;
}

/*---------------General programs-------------*/

// Kinds of general programs: cycle type, polygon type (as in CombinerKey) and use of LOD.
static
u32 _generalKind(u32 _cycleType, bool _isRect, bool _useLod)
{
	return _cycleType | (_isRect ? 4U : 0U) | (_useLod ? 8U : 0U);
}

bool CombinerProgramBuilder::isGeneralProgramForRect(u32 _kind)
{
	return (_kind & 4U) != 0;
}

// Signs of the first stage, as compileCombiner() writes them.
static
void _setSigns(GeneralCombinerSettings & _settings, const CombinerKey & _key)
{
	gDPCombine combine;
	combine.mux = _key.getMux();
	_settings.stages[0] = combinedColorC(combine) ? 1 : (combinedColorABD(combine) ? 2 : 0);
	_settings.stages[1] = combinedAlphaC(combine) ? 1 : (combinedAlphaABD(combine) ? 2 : 0);
}

void CombinerProgramBuilder::_writeGeneralFunctions(std::stringstream & ssShader) const
{
	ssShader <<
		"uniform lowp ivec4 uGeneralColor1;\n"
		"uniform lowp ivec4 uGeneralColor2;\n"
		"uniform lowp ivec4 uGeneralAlpha1;\n"
		"uniform lowp ivec4 uGeneralAlpha2;\n"
		"uniform lowp ivec4 uGeneralMix;\n"
		"uniform lowp ivec4 uGeneralStages;\n"
		"uniform lowp ivec4 uGeneralTextures;\n"
		"uniform lowp int uGeneralLight;\n";

	const char * params = "(in lowp int _input, in lowp vec4 combined_color, in lowp vec4 readtex0, in lowp vec4 readtex1, in lowp vec4 vec_color, in lowp float lod_frac)\n";
	ssShader << "lowp vec3 generalColor" << params << "{\n  switch (_input) {\n";
	for (u32 i = G_GCI_COMBINED; i < G_GCI_HW_LIGHT; ++i) {
		if (i != G_GCI_ZERO)
			ssShader << "  case " << i << ": return vec3(" << ColorInput[i] << ");\n";
	}
	ssShader << "  }\n  return vec3(0.0);\n}\n";
	ssShader << "lowp float generalAlpha" << params << "{\n  switch (_input) {\n";
	for (u32 i = G_GCI_COMBINED; i < G_GCI_HW_LIGHT; ++i) {
		if (i != G_GCI_ZERO)
			ssShader << "  case " << i << ": return " << AlphaInput[i] << ";\n";
	}
	ssShader << "  }\n  return 0.0;\n}\n";
}

static
void _writeGeneralStage(std::stringstream & ssShader, const char * _result, const char * _function, const char * _inputs, u32 _mix)
{
	static const char * names[] = { "A", "B", "C", "D" };
	const char * type = _function[7] == 'C' ? "vec3" : "float";
	ssShader << "  {\n";
	for (u32 i = 0; i < 4; ++i)
		ssShader << "  lowp " << type << " in" << names[i] << " = " << _function << "(" << _inputs << "[" << i << "], combined_color, readtex0, readtex1, vec_color, lod_frac);\n";
	ssShader << "  " << _result << " = uGeneralMix[" << _mix << "] != 0 ? mix(inB, inA, inC) : (inA - inB)*inC + inD;\n  }\n";
}

std::string CombinerProgramBuilder::_getGeneralCombiner() const
{
	const bool twoCycles = CombinerProgramBuilder::s_cycleType == G_CYC_2CYCLE;
	std::stringstream ssShader;
	if (!twoCycles)
		ssShader << "  lowp vec4 combined_color;\n";
	ssShader << "  combined_color = vec4(0.0);\n";

	_writeGeneralStage(ssShader, "alpha1", "generalAlpha", "uGeneralAlpha1", 1);
	if (twoCycles) {
		ssShader << "  if (uGeneralStages[1] == 1) {\n";
		_writeSignExtendAlphaC(ssShader);
		ssShader << "  } else if (uGeneralStages[1] == 2) {\n";
		_writeSignExtendAlphaABD(ssShader);
		ssShader << "  }\n";
	}
	_writeAlphaTest(ssShader);

	_writeGeneralStage(ssShader, "color1", "generalColor", "uGeneralColor1", 0);
	if (!twoCycles) {
		ssShader << "  if (uCvgXAlpha != 0 && alpha1 < 0.125) discard;" << std::endl;
		ssShader << "  lowp vec4 cmbRes = vec4(color1, alpha1);" << std::endl;
	} else {
		ssShader << "  if (uGeneralStages[0] == 1) {\n";
		_writeSignExtendColorC(ssShader);
		ssShader << "  } else if (uGeneralStages[0] == 2) {\n";
		_writeSignExtendColorABD(ssShader);
		ssShader << "  }\n";

		ssShader << "  combined_color = vec4(color1, alpha1);" << std::endl;
		ssShader << "  alpha2 = alpha1;\n  if (uGeneralStages[3] == 2)\n";
		_writeGeneralStage(ssShader, "alpha2", "generalAlpha", "uGeneralAlpha2", 3);
		ssShader << "  if (uCvgXAlpha != 0 && alpha2 < 0.125) discard;" << std::endl;
		ssShader << "  color2 = color1;\n  if (uGeneralStages[2] == 2)\n";
		_writeGeneralStage(ssShader, "color2", "generalColor", "uGeneralColor2", 2);
		ssShader << "  lowp vec4 cmbRes = vec4(color2, alpha2);" << std::endl;
	}

	_writeCombinerResult(ssShader);
	return ssShader.str();
}

void CombinerProgramBuilder::_writeGeneralReadTextures(std::stringstream & ssShader, bool _useLod) const
{
	ssShader << "  if (uGeneralTextures[0] != 0) {\n";
	_writeFragmentClampWrapMirrorEngineTex0(ssShader);
	ssShader << "  }\n  if (uGeneralTextures[1] != 0) {\n";
	_writeFragmentClampWrapMirrorEngineTex1(ssShader);
	ssShader << "  }\n";

	if (_useLod) {
		_writeFragmentReadTexMipmap(ssShader);
		return;
	}

	const u32 filtered = 3, converted = 0;
	const TextureConvert textureConvert = CombinerProgramBuilder::s_textureConvert;
	ssShader << "  lowp vec4 texture0 = vec4(0.0), texture1 = vec4(0.0);\n";
	ssShader << "  if (uGeneralTextures[0] != 0) {\n  if (uGeneralTextures[2] != 0) {\n";
	CombinerProgramBuilder::s_textureConvert.setMode(filtered);
	_writeFragmentReadTex0(ssShader);
	ssShader << "  texture0 = readtex0;\n  } else {\n";
	CombinerProgramBuilder::s_textureConvert.setMode(converted);
	_writeFragmentReadTex0(ssShader);
	ssShader << "  texture0 = readtex0;\n  }\n  }\n";
	ssShader << "  if (uGeneralTextures[1] != 0) {\n  lowp vec4 readtex0 = texture0;\n  if (uGeneralTextures[3] != 0) {\n";
	CombinerProgramBuilder::s_textureConvert.setMode(filtered);
	_writeFragmentReadTex1(ssShader);
	ssShader << "  texture1 = readtex1;\n  } else {\n";
	CombinerProgramBuilder::s_textureConvert.setMode(converted);
	_writeFragmentReadTex1(ssShader);
	ssShader << "  texture1 = readtex1;\n  }\n  }\n";
	ssShader << "  lowp vec4 readtex0 = texture0, readtex1 = texture1;\n  lowp float lod_frac = 0.0;\n";
	CombinerProgramBuilder::s_textureConvert = textureConvert;
}

std::size_t CombinerProgramBuilder::writeGeneralShaders()
{
	std::string allShaders;
	for (u32 kind = 0; kind < 16; ++kind) {
		const u32 cycleType = kind & 3U;
		const bool isRect = isGeneralProgramForRect(kind);
		const bool useLod = (kind & 8U) != 0;
		if (cycleType > G_CYC_2CYCLE)
			continue;

		CombinerProgramBuilder::s_cycleType = cycleType;
		// Declares both ways to read a texture.
		CombinerProgramBuilder::s_textureConvert.setMode(1);
		// RMG-K: also draws for rectangles that read their own pixels. Noise stays per native pixel until the program is built.
		CombinerProgramBuilder::s_ownPixels = isRect;
		CombinerProgramBuilder::s_pixelNoise = false;

		CombinerInputs inputs;
		for (u32 i = G_GCI_COMBINED; i < G_GCI_HW_LIGHT; ++i) {
			if (i != G_GCI_LOD_FRACTION || useLod)
				inputs.addInput(i);
		}
		if (!isRect && config.generalEmulation.enableHWLighting != 0)
			inputs.addInput(G_GCI_HW_LIGHT);

		m_generalShaders[kind] = _getFragmentShader(inputs, _getGeneralCombiner(), isRect, true);
		allShaders += m_generalShaders[kind];
	}
	return std::hash<std::string>()(allShaders);
}

void CombinerProgramBuilder::startGeneralPrograms()
{
	for (auto & shader : m_generalShaders) {
		if (m_generalPrograms.count(shader.first) == 0)
			m_generalPrograms[shader.first] = std::make_shared<GeneralCombinerProgram>(
				_startProgram(shader.second, isGeneralProgramForRect(shader.first), true), false);
	}
	m_generalShaders.clear();

	// Waits for the programs here, before the game draws. Usually they come from the storage.
	for (auto & program : m_generalPrograms)
		program.second->isValid();
}

std::shared_ptr<GeneralCombinerProgram> CombinerProgramBuilder::_getGeneralProgram(const CombinerKey & _key, const CombinerInputs & _inputs) const
{
	auto iter = m_generalPrograms.find(_generalKind(_key.getCycleType(), _key.isRectKey(), _inputs.usesLOD()));
	if (iter == m_generalPrograms.end() || !iter->second->isValid())
		return nullptr;
	return iter->second;
}

void CombinerProgramBuilder::updatePending()
{
	if (m_pending.empty())
		return;
	CombinerProgramImpl * program = m_pending.front();
	const auto now = std::chrono::steady_clock::now();
	if (!program->isStarted()) {
		program->start();
		m_startTime = now;
	} else if (now - m_startTime < std::chrono::milliseconds(50)) {
		// The driver answers late while it reads the text.
		return;
	} else if (program->isComplete())
		program->finish();
}

graphics::CombinerProgram * CombinerProgramBuilder::buildCombinerProgram(Combiner & _color,
																		Combiner & _alpha,
																		const CombinerKey & _key)
{
	CombinerProgramBuilder::s_cycleType = _key.getCycleType();
	CombinerProgramBuilder::s_textureConvert.setMode(_key.getBilerp());
	CombinerProgramBuilder::s_ownPixels = _key.isOwnPixelsKey();
	CombinerProgramBuilder::s_pixelNoise = _key.isPixelNoiseKey();

	std::string strCombiner;
	CombinerInputs combinerInputs(compileCombiner(_key, _color, _alpha, strCombiner));

	const bool bIsRect = _key.isRectKey();
	const bool bUseHWLight = !bIsRect && // Rects not use lighting
							 isHWLightingAllowed() &&
							 combinerInputs.usesShadeColor();

	if (bUseHWLight)
		combinerInputs.addInput(G_GCI_HW_LIGHT);

	const std::string strFragmentShader = _getFragmentShader(combinerInputs, strCombiner, bIsRect, false);
	const bool bUseTextures = combinerInputs.usesTexture();

	std::shared_ptr<GeneralCombinerProgram> general = _getGeneralProgram(_key, combinerInputs);
	if (general) {
		GeneralCombinerSettings settings;
		settings.setStages(_color, _alpha);
		_setSigns(settings, _key);
		settings.textures[0] = combinerInputs.usesTile(0) ? 1 : 0;
		settings.textures[1] = combinerInputs.usesTile(1) ? 1 : 0;
		settings.textures[2] = CombinerProgramBuilder::s_textureConvert.getBilerp0() ? 1 : 0;
		settings.textures[3] = CombinerProgramBuilder::s_textureConvert.getBilerp1() ? 1 : 0;
		settings.light = bUseHWLight ? 1 : 0;
		return new CombinerProgramImpl(_key,
			[=]() { return _startProgram(strFragmentShader, bIsRect, bUseTextures); },
			m_useProgram, combinerInputs, this, m_uniformFactory.get(), general, settings);
	}

	const GLuint program = _startProgram(strFragmentShader, bIsRect, bUseTextures);
	assert(Utils::checkProgramLinkStatus(program));

	UniformGroups uniforms;
	m_uniformFactory->buildUniforms(program, combinerInputs, _key, uniforms);

	return new CombinerProgramImpl(_key, program, m_useProgram, combinerInputs, std::move(uniforms));
}

std::string CombinerProgramBuilder::_getFragmentShader(const CombinerInputs & _inputs,
	const std::string & _strCombiner,
	bool _isRect,
	bool _isGeneral) const
{
	const bool bUseLod = _inputs.usesLOD();
	const bool bUseTextures = _inputs.usesTexture();
	const bool bUseHWLight = _inputs.usesHwLighting();

	std::stringstream ssShader;

	/* Write headers */
	_writeFragmentHeader(ssShader);

	if (bUseTextures) {
		_writeFragmentGlobalVariablesTex(ssShader);

		if (CombinerProgramBuilder::s_cycleType == G_CYC_2CYCLE && config.generalEmulation.enableLegacyBlending == 0)
			ssShader << "uniform lowp ivec4 uBlendMux2;" << std::endl << "uniform lowp int uForceBlendCycle2;" << std::endl;

		if (CombinerProgramBuilder::s_cycleType <= G_CYC_2CYCLE)
			_writeFragmentHeaderDither(ssShader);
		_writeFragmentHeaderNoise(ssShader);
		_writeFragmentHeaderWriteDepth(ssShader);
		_writeFragmentHeaderDepthCompare(ssShader);
		_writeFragmentHeaderReadMSTex(ssShader);
		_writeFragmentHeaderClampWrapMirrorEngine(ssShader);
		if (bUseLod)
			_writeFragmentHeaderMipMap(ssShader);
		else if (CombinerProgramBuilder::s_cycleType < G_CYC_COPY)
			_writeFragmentHeaderReadTex(ssShader);
		else
			_writeFragmentHeaderReadTexCopyMode(ssShader);
	} else {
		_writeFragmentGlobalVariablesNotex(ssShader);

		if (CombinerProgramBuilder::s_cycleType == G_CYC_2CYCLE && config.generalEmulation.enableLegacyBlending == 0)
			ssShader << "uniform lowp ivec4 uBlendMux2;" << std::endl << "uniform lowp int uForceBlendCycle2;" << std::endl;

		if (CombinerProgramBuilder::s_cycleType <= G_CYC_2CYCLE)
			_writeFragmentHeaderDither(ssShader);
		_writeFragmentHeaderNoise(ssShader);
		_writeFragmentHeaderWriteDepth(ssShader);
		_writeFragmentHeaderDepthCompare(ssShader);
	}

	if (bUseHWLight)
		_writeFragmentHeaderCalcLight(ssShader);

	if (_isGeneral)
		_writeGeneralFunctions(ssShader);

	/* Write body */
	if (CombinerProgramBuilder::s_cycleType == G_CYC_2CYCLE)
		_writeFragmentMain2Cycle(ssShader);
	else
		_writeFragmentMain(ssShader);


	if (CombinerProgramBuilder::s_cycleType <= G_CYC_2CYCLE)
		_writeFragmentBlendMux(ssShader);

	if (CombinerProgramBuilder::s_cycleType <= G_CYC_2CYCLE && m_useCoverage)
		_writeShaderCoverage(ssShader);
	else
		ssShader << "cvg = 1.0; \n" << std::endl;


	if (bUseTextures) {
		_writeFragmentCorrectTexCoords(ssShader);
	}

	if (_isGeneral) {
		_writeGeneralReadTextures(ssShader, bUseLod);
	} else if (bUseTextures) {
		if (_inputs.usesTile(0))
		{
			_writeFragmentClampWrapMirrorEngineTex0(ssShader);
		}
		if (_inputs.usesTile(1))
		{
			_writeFragmentClampWrapMirrorEngineTex1(ssShader);
		}

		if (bUseLod) {
			_writeFragmentReadTexMipmap(ssShader);
		} else {
			if (CombinerProgramBuilder::s_cycleType < G_CYC_COPY) {
				if (_inputs.usesTile(0))
					_writeFragmentReadTex0(ssShader);
				else
					ssShader << "  lowp vec4 readtex0;" << std::endl;

				if (_inputs.usesTile(1))
					_writeFragmentReadTex1(ssShader);
			} else
				_writeFragmentReadTexCopyMode(ssShader);
		}
	}

	if (bUseHWLight && _isGeneral)
		ssShader << "  if (uGeneralLight != 0) calc_light(vNumLights, shadeColor.rgb, input_color);\n  else input_color = shadeColor.rgb;\n";
	else if (bUseHWLight)
		ssShader << "  calc_light(vNumLights, shadeColor.rgb, input_color);" << std::endl;
	else
		ssShader << "  input_color = shadeColor.rgb;" << std::endl;

	ssShader << "  vec_color = vec4(input_color, shadeColor.a);" << std::endl;
	ssShader << _strCombiner << std::endl;

	if (config.frameBufferEmulation.N64DepthCompare != Config::dcDisable)
		_writeFragmentCallN64Depth(ssShader);
	else
		_writeFragmentRenderTarget(ssShader);

	// End of Main() function
	_writeShaderFragmentMainEnd(ssShader);

	/* Write other functions */
	if (bUseHWLight)
		_writeShaderCalcLight(ssShader);

	if (bUseTextures) {
		_writeShaderClampWrapMirrorEngine(ssShader);
		if (bUseLod)
			_writeShaderMipmap(ssShader);
		else {
			if (CombinerProgramBuilder::s_cycleType < G_CYC_COPY)
				_writeShaderReadtex(ssShader);
			else
				_writeShaderReadtexCopyMode(ssShader);
		}
	}

	_writeShaderNoise(ssShader);

	if (CombinerProgramBuilder::s_cycleType <= G_CYC_2CYCLE)
		_writeShaderDither(ssShader);

	_writeShaderWriteDepth(ssShader);

	_writeShaderN64DepthCompare(ssShader);

	_writeShaderN64DepthRender(ssShader);

	return ssShader.str();
}

GLuint CombinerProgramBuilder::_startProgram(const std::string & _strFragmentShader, bool _isRect, bool _useTextures) const
{
	// Calls that need an answer from the driver come before the compilation, or they wait for it.
	GLuint program = glCreateProgram();
	Utils::locateAttributes(program, _isRect, _useTextures);
	if (_isRect)
		glAttachShader(program, _useTextures ? _getVertexShaderTexturedRect() : _getVertexShaderRect());
	else
		glAttachShader(program, _useTextures ? _getVertexShaderTexturedTriangle() : _getVertexShaderTriangle());

	GLuint fragmentShader = glCreateShader(GL_FRAGMENT_SHADER);
	const GLchar * strShaderData = _strFragmentShader.data();
	glShaderSource(fragmentShader, 1, &strShaderData, nullptr);
	glCompileShader(fragmentShader);
	if (!Utils::checkShaderCompileStatus(fragmentShader))
		Utils::logErrorShader(GL_FRAGMENT_SHADER, _strFragmentShader);

	glAttachShader(program, fragmentShader);
	if (CombinerInfo::get().isShaderCacheSupported()) {
		if (IS_GL_FUNCTION_VALID(ProgramParameteri))
			glProgramParameteri(program, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
	}
	glLinkProgram(program);
	glDeleteShader(fragmentShader);
	return program;
}

CombinerProgramBuilder::CombinerProgramBuilder(const opengl::GLInfo & _glinfo, opengl::CachedUseProgram * _useProgram,
	std::unique_ptr<CombinerProgramUniformFactory> _uniformFactory)
: m_uniformFactory(std::move(_uniformFactory))
, m_useProgram(_useProgram)
, m_useCoverage(_glinfo.coverage && config.generalEmulation.enableCoverage != 0)
, m_useGeneralPrograms(_glinfo.parallelShaderCompile)
{
}

CombinerProgramBuilder::~CombinerProgramBuilder()
{
}

}
