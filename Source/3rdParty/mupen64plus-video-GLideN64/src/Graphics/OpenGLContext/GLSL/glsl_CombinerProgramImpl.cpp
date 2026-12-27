#include <algorithm>
#include <fstream>
#include <assert.h>
#include <Combiner.h>
#include <Graphics/OpenGLContext/opengl_CachedFunctions.h>
#include <Graphics/OpenGLContext/opengl_Utils.h>
#include "glsl_Utils.h"
#include "glsl_CombinerProgramImpl.h"
#include "glsl_CombinerProgramBuilder.h"
#include "glsl_CombinerProgramUniformFactory.h"
#include "glsl_GeneralCombinerProgram.h"

using namespace glsl;

CombinerProgramImpl::CombinerProgramImpl(const CombinerKey & _key,
	GLuint _program,
	opengl::CachedUseProgram * _useProgram,
	const CombinerInputs & _inputs,
	UniformGroups && _uniforms)
: m_bNeedUpdate(true)
, m_key(_key)
, m_program(_program)
, m_useProgram(_useProgram)
, m_inputs(_inputs)
, m_uniforms(std::move(_uniforms))
{
}

CombinerProgramImpl::CombinerProgramImpl(const CombinerKey & _key,
	std::function<GLuint()> _start,
	opengl::CachedUseProgram * _useProgram,
	const CombinerInputs & _inputs,
	CombinerProgramBuilder * _builder,
	CombinerProgramUniformFactory * _uniformFactory,
	std::shared_ptr<GeneralCombinerProgram> _general,
	const GeneralCombinerSettings & _settings)
: m_bNeedUpdate(true)
, m_key(_key)
, m_useProgram(_useProgram)
, m_inputs(_inputs)
, m_pending(true)
, m_start(std::move(_start))
, m_builder(_builder)
, m_uniformFactory(_uniformFactory)
, m_general(std::move(_general))
, m_generalSettings(new GeneralCombinerSettings(_settings))
{
	m_builder->addPending(this);
}

CombinerProgramImpl::~CombinerProgramImpl()
{
	if (m_pending)
		m_builder->removePending(this);
	m_useProgram->useProgram(graphics::ObjectHandle::null);
	glDeleteProgram(GLuint(m_program));
}

void CombinerProgramImpl::activate()
{
	m_useProgram->useProgram(m_general ? graphics::ObjectHandle(m_general->getProgram()) : m_program);
}

void CombinerProgramImpl::start()
{
	if (!m_start)
		return;
	m_program = graphics::ObjectHandle(m_start());
	m_start = nullptr;
}

bool CombinerProgramImpl::isComplete() const
{
	GLint complete = GL_FALSE;
	glGetProgramiv(GLuint(m_program), GL_COMPLETION_STATUS_ARB, &complete);
	return complete != GL_FALSE;
}

void CombinerProgramImpl::finish()
{
	if (!m_pending)
		return;
	start();
	m_builder->removePending(this);
	m_pending = false;
	if (Utils::checkProgramLinkStatus(GLuint(m_program), true))
		m_uniformFactory->buildUniforms(GLuint(m_program), m_inputs, m_key, m_uniforms);
	else
		m_failed = true;
}

void CombinerProgramImpl::update(bool _force)
{
	if (m_general) {
		// A program that can not be built leaves the general program in place.
		if (m_pending || m_failed) {
			m_useProgram->useProgram(graphics::ObjectHandle(m_general->getProgram()));
			m_general->update(*m_generalSettings, m_inputs, m_key, *m_uniformFactory, _force);
			return;
		}
		m_general.reset();
		m_generalSettings.reset();
	}
	_force |= m_bNeedUpdate;
	m_bNeedUpdate = false;
	m_useProgram->useProgram(m_program);
	for (auto it = m_uniforms.begin(); it != m_uniforms.end(); ++it)
		(*it)->update(_force);
}

const CombinerKey & CombinerProgramImpl::getKey() const
{
	return m_key;
}

bool CombinerProgramImpl::usesTexture() const
{
	return m_inputs.usesTexture();
}

bool CombinerProgramImpl::usesTile(u32 _t) const
{
	return m_inputs.usesTile(_t);
}

bool CombinerProgramImpl::usesShade() const
{
	return m_inputs.usesShade();
}

bool CombinerProgramImpl::usesLOD() const
{
	return m_inputs.usesLOD();
}

bool CombinerProgramImpl::usesHwLighting() const
{
	return m_inputs.usesHwLighting();
}

bool CombinerProgramImpl::getBinaryForm(std::vector<char> & _buffer)
{
	if (m_pending || m_failed)
		return false;

	GLint  binaryLength;
	glGetProgramiv(GLuint(m_program), GL_PROGRAM_BINARY_LENGTH, &binaryLength);

	if (binaryLength < 1)
		return false;

	std::vector<char> binary(binaryLength);

	GLenum binaryFormat;
	glGetProgramBinary(GLuint(m_program), binaryLength, &binaryLength, &binaryFormat, binary.data());
	if (opengl::Utils::isGLError())
		return false;

	u64 key = m_key.getMux();
	int inputs(m_inputs);

	int totalSize = sizeof(key)+sizeof(inputs)+sizeof(binaryFormat)+
		sizeof(binaryLength)+binaryLength;
	_buffer.resize(totalSize);

	char* keyData = reinterpret_cast<char*>(&key);
	std::copy_n(keyData, sizeof(key), _buffer.data());
	int offset = sizeof(key);

	char* inputData = reinterpret_cast<char*>(&inputs);
	std::copy_n(inputData, sizeof(inputs), _buffer.data() + offset);
	offset += sizeof(inputs);

	char* binaryFormatData = reinterpret_cast<char*>(&binaryFormat);
	std::copy_n(binaryFormatData, sizeof(binaryFormat), _buffer.data() + offset);
	offset += sizeof(binaryFormat);

	char* binaryLengthData = reinterpret_cast<char*>(&binaryLength);
	std::copy_n(binaryLengthData, sizeof(binaryLength), _buffer.data() + offset);
	offset += sizeof(binaryLength);

	std::copy_n(binary.data(), binaryLength, _buffer.data() + offset);

	return true;
}
