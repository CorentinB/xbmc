// SPDX-License-Identifier: GPL-2.0-or-later
#include "GuiOutputPicture.h"

#include "system_gl.h"
#include "utils/log.h"

#include <array>
#include <string>

using namespace KODI::WINDOWING::GBM;

namespace
{
constexpr char VERTEX[] = R"(
void main()
{
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

constexpr char FRAGMENT[] = R"(
uniform sampler2D gui;
uniform vec2 inputRange;
uniform vec2 outputRange;
uniform float white;
out vec4 color;

float linearize(float value)
{
  return value <= 0.04045 ? value / 12.92 : pow((value + 0.055) / 1.055, 2.4);
}

vec3 pq(vec3 light)
{
  vec3 p = pow(max(light, vec3(0.0)), vec3(2610.0 / 16384.0));
  return pow((3424.0 / 4096.0 + 2413.0 / 128.0 * p) /
             (1.0 + 2392.0 / 128.0 * p), vec3(2523.0 / 32.0));
}

void main()
{
  vec3 encoded = clamp((texelFetch(gui, ivec2(gl_FragCoord.xy), 0).rgb - inputRange.y) /
                       inputRange.x, 0.0, 1.0);
  vec3 linear = vec3(linearize(encoded.r), linearize(encoded.g), linearize(encoded.b));
  const mat3 toBT2020 = mat3(
    0.627404, 0.069097, 0.016391,
    0.329283, 0.919540, 0.088013,
    0.043313, 0.011362, 0.895596);
  color = vec4(pq(clamp(toBT2020 * linear, 0.0, 1.0) * white) *
               outputRange.x + outputRange.y, 1.0);
}
)";

GLuint Compile(GLenum type, const std::string& header, const char* body)
{
  const auto shader = glCreateShader(type);
  if (!shader)
    return 0;
  const char* source[]{header.c_str(), body};
  glShaderSource(shader, 2, source, nullptr);
  glCompileShader(shader);
  GLint compiled{};
  glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
  if (compiled)
    return shader;
  char log[1024]{};
  glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
  CLog::Log(LOGERROR, "CB1 GUI output shader: {}", log);
  glDeleteShader(shader);
  return 0;
}
} // namespace

CGuiOutputPicture::~CGuiOutputPicture()
{
  Reset();
}

bool CGuiOutputPicture::Prepare(bool gles)
{
  if (m_program)
    return true;
  const std::string header = gles ? "#version 300 es\nprecision highp float;\nprecision highp int;\n" :
                                   "#version 150\n";
  const auto vs = Compile(GL_VERTEX_SHADER, header, VERTEX);
  const auto fs = Compile(GL_FRAGMENT_SHADER, header, FRAGMENT);
  if (vs && fs)
  {
    m_program = glCreateProgram();
    glAttachShader(m_program, vs);
    glAttachShader(m_program, fs);
    glLinkProgram(m_program);
  }
  if (vs)
    glDeleteShader(vs);
  if (fs)
    glDeleteShader(fs);
  if (!m_program)
    return false;
  GLint linked{};
  glGetProgramiv(m_program, GL_LINK_STATUS, &linked);
  if (linked)
  {
    m_inputRange = glGetUniformLocation(m_program, "inputRange");
    m_outputRange = glGetUniformLocation(m_program, "outputRange");
    m_white = glGetUniformLocation(m_program, "white");
    glGenVertexArrays(1, &m_vao);
    glGenTextures(1, &m_input);
    if (m_vao && m_input)
      return true;
  }
  Reset();
  return false;
}

bool CGuiOutputPicture::Render(int width, int height, unsigned whiteNits, bool limited,
                               unsigned framebuffer)
{
  if (!m_program || width <= 0 || height <= 0 || glGetError() != GL_NO_ERROR)
    return false;
  GLint program{}, vao{}, input{}, sampler{}, active{}, draw{}, read{}, viewport[4]{};
  GLboolean mask[4]{};
  glGetIntegerv(GL_CURRENT_PROGRAM, &program);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_VIEWPORT, viewport);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  glActiveTexture(GL_TEXTURE0);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &input);
  glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
  glBindSampler(0, 0);
  glBindTexture(GL_TEXTURE_2D, m_input);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  if (m_width != width || m_height != height)
  {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    m_width = width;
    m_height = height;
  }
  glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, width, height);
  constexpr std::array<GLenum, 6> caps{GL_BLEND, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST,
                                      GL_DITHER, GL_CULL_FACE};
  std::array<GLboolean, caps.size()> enabled{};
  for (size_t i = 0; i < caps.size(); ++i)
  {
    enabled[i] = glIsEnabled(caps[i]);
    glDisable(caps[i]);
  }
  bool okay = glGetError() == GL_NO_ERROR;
  if (okay)
  {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
    glViewport(0, 0, width, height);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(m_program);
    glBindVertexArray(m_vao);
    glUniform2f(m_inputRange, limited ? 219.0f / 255.0f : 1.0f, limited ? 16.0f / 255.0f : 0.0f);
    glUniform2f(m_outputRange, limited && !framebuffer ? 876.0f / 1023.0f : 1.0f,
                              limited && !framebuffer ? 64.0f / 1023.0f : 0.0f);
    glUniform1f(m_white, whiteNits / 10000.0f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    okay = glGetError() == GL_NO_ERROR;
  }
  for (size_t i = 0; i < caps.size(); ++i)
    if (enabled[i])
      glEnable(caps[i]);
  glUseProgram(program);
  glBindVertexArray(vao);
  glBindTexture(GL_TEXTURE_2D, input);
  glBindSampler(0, sampler);
  glActiveTexture(active);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  if (!okay)
    m_width = m_height = 0;
  return okay;
}

void CGuiOutputPicture::Reset()
{
  if (m_input)
    glDeleteTextures(1, &m_input);
  if (m_vao)
    glDeleteVertexArrays(1, &m_vao);
  if (m_program)
    glDeleteProgram(m_program);
  m_input = m_vao = m_program = 0;
  m_width = m_height = 0;
}
