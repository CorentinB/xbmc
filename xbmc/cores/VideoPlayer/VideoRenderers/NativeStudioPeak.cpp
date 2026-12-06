/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "NativeStudioPeak.h"

#include "rendering/MatrixGL.h"

#include <GLES3/gl3.h>

namespace CB1::ToneCurves
{
float ReadNativeStudioPeak(const int (&region)[4], const NativePeakSignal& signal,
                           const std::function<bool(const float*)>& replay,
                           NativeDynamicPeak* dynamic, bool studio)
{
  using namespace KODI::RENDERING::CAPTURE;
  if (region[2] <= 0 || region[3] <= 0)
    return -1.0f;
  GLint read{}, draw{}, bits{}, packBuffer{}, unpackBuffer{}, pack[4]{};
  const GLenum packNames[] = {GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS,
                              GL_PACK_SKIP_PIXELS};
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_RED_BITS, &bits);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
  glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer);
  for (unsigned i = 0; i < 4; ++i)
    glGetIntegerv(packNames[i], &pack[i]);
  if (bits < 8 || glGetError() != GL_NO_ERROR)
    return -1.0f;
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  for (unsigned i = 0; i < 4; ++i)
    glPixelStorei(packNames[i], i == 0 ? 4 : 0);

  ReadbackBuffer pixels;
  bool ok = false;
  if (!replay)
  {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, draw);
    ok = ReadScaledFramebufferRegion(region[0], region[1], region[2], region[3],
                                     640, 360, bits, false, pixels);
  }
  else
  {
    GLint viewport[4]{}, active{}, texture{}, program{};
    GLboolean writeMask[4]{};
    const GLenum caps[] = {GL_SCISSOR_TEST, GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_STENCIL_TEST};
    GLboolean enabled[5]{};
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetBooleanv(GL_COLOR_WRITEMASK, writeMask);
    for (unsigned i = 0; i < 5; ++i)
    {
      enabled[i] = glIsEnabled(caps[i]);
      glDisable(caps[i]);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);

    const double scale = !dynamic ? std::min({1.0, 640.0 / region[2], 360.0 / region[3]}) :
        std::min({1.0, 128.0 / region[2], 72.0 / region[3]});
    const int width = std::max(1, static_cast<int>(region[2] * scale));
    const int height = std::max(1, static_cast<int>(region[3] * scale));
    GLuint framebuffer{}, target{};
    glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target);
    glTexImage2D(GL_TEXTURE_2D, 0, bits > 8 ? GL_RGB10_A2 : GL_RGBA8, width, height,
                 0, GL_RGBA, bits > 8 ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE,
                 nullptr);
    glBindTexture(GL_TEXTURE_2D, texture);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    if (framebuffer && target && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
        glGetError() == GL_NO_ERROR)
    {
      // Transform clip coordinates into the exact visible video rect before
      // scaling; nearest/linear native sampling needs no mipmapped filter.
      const float sx = float(viewport[2]) / region[2];
      const float sy = float(viewport[3]) / region[3];
      const float tx = (2.0f * (viewport[0] - region[0]) + viewport[2]) / region[2] - 1.0f;
      const float ty = (2.0f * (viewport[1] - region[1]) + viewport[3]) / region[3] - 1.0f;
      const float* original = glMatrixProject.Get();
      float projection[16];
      std::copy_n(original, 16, projection);
      for (unsigned i = 0; i < 16; i += 4)
      {
        projection[i] = sx * original[i] + tx * original[i + 3];
        projection[i + 1] = sy * original[i + 1] + ty * original[i + 3];
      }
      glViewport(0, 0, width, height);
      const GLfloat clear[4]{};
      glClearBufferfv(GL_COLOR, 0, clear);
      if (replay(projection) && glGetError() == GL_NO_ERROR)
      {
        if (studio)
          ok = ReadFramebufferRegion(0, 0, width, height, std::min(bits, 10), false, pixels);
        if (dynamic)
          dynamic->Queue(width, height, bits, signal);
      }
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &target);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glColorMask(writeMask[0], writeMask[1], writeMask[2], writeMask[3]);
    for (unsigned i = 0; i < 5; ++i)
      if (enabled[i])
        glEnable(caps[i]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glActiveTexture(active);
    glUseProgram(program);
  }

  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  for (unsigned i = 0; i < 4; ++i)
    glPixelStorei(packNames[i], pack[i]);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, packBuffer);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpackBuffer);
  const bool clean = glGetError() == GL_NO_ERROR;
  return ok && clean ? DecodeNativeStudioPeak(pixels, signal) : -1.0f;
}
namespace
{
constexpr int SCOPE_WIDTH = 96;
constexpr int SCOPE_HEIGHT = 54;
constexpr size_t SCOPE_BYTES = SCOPE_WIDTH * SCOPE_HEIGHT * 4;
}

NativeVideoAnalyzer::~NativeVideoAnalyzer()
{
  Reset();
}

void NativeVideoAnalyzer::Reset()
{
  if (m_pending)
    glDeleteSync(m_pending);
  if (m_buffer)
    glDeleteBuffers(1, &m_buffer);
  if (m_fbo)
    glDeleteFramebuffers(1, &m_fbo);
  if (m_texture)
    glDeleteTextures(1, &m_texture);
  m_pending = nullptr;
  m_buffer = m_fbo = m_texture = 0;
  m_depth = 0;
  m_point = {};
  m_confirmed = false;
}

void NativeVideoAnalyzer::Collect()
{
  using namespace KODI::RENDERING::CAPTURE;
  if (!m_pending)
    return;

  const GLenum status = glClientWaitSync(m_pending, 0, 0);
  if (status == GL_TIMEOUT_EXPIRED)
    return;

  glDeleteSync(m_pending);
  m_pending = nullptr;
  if (status == GL_WAIT_FAILED || !m_confirmed || !VideoAnalyzer().Active())
    return;

  GLint previous = 0;
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, m_buffer);
  ReadbackBuffer pixels;
  if (const auto* data = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, SCOPE_BYTES, GL_MAP_READ_BIT))
  {
    pixels.pixels = std::make_unique<uint8_t[]>(SCOPE_BYTES);
    std::memcpy(pixels.pixels.get(), data, SCOPE_BYTES);
    if (!glUnmapBuffer(GL_PIXEL_PACK_BUFFER))
      pixels.pixels.reset();
  }
  glBindBuffer(GL_PIXEL_PACK_BUFFER, previous);
  pixels.width = SCOPE_WIDTH;
  pixels.height = SCOPE_HEIGHT;
  pixels.stride = SCOPE_WIDTH * 4;
  pixels.format = m_depth > 8 ? AV_PIX_FMT_X2BGR10LE : AV_PIX_FMT_RGBA;

  AnalyzerScopes scopes;
  AnalyzerImage image;
  if (DecodeNativeStudioPeak(pixels, m_signal, nullptr, 1.0f, &image) >= 0)
  {
    scopes.output = AnalyzeStudioImage(image);
    m_point.outputPeak = scopes.output->peak;
    if (m_identical)
    {
      scopes.input = scopes.output;
      m_point.measuredPeak = m_point.outputPeak;
    }
  }
  VideoAnalyzer().Publish(m_key, m_point, scopes);
}

void NativeVideoAnalyzer::Queue(const KODI::RENDERING::CAPTURE::AnalyzerKey& key,
                                KODI::RENDERING::CAPTURE::AnalyzerPoint point,
                                const int (&region)[4], const NativePeakSignal& signal,
                                bool passthrough)
{
  Collect();
  if (m_pending || (m_key == key && m_point.picture == point.picture) ||
      region[2] <= 0 || region[3] <= 0)
    return;

  GLint depth{}, read{}, draw{}, texture{}, pack{}, packState[4]{};
  const GLenum packFields[]{GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS, GL_PACK_SKIP_PIXELS};
  glGetIntegerv(GL_RED_BITS, &depth);
  if (depth < 8)
    return;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
  for (unsigned i = 0; i < 4; ++i)
    glGetIntegerv(packFields[i], &packState[i]);
  if (glGetError() != GL_NO_ERROR)
    return;

  if (m_depth != depth)
  {
    Reset();
    glGenTextures(1, &m_texture);
    glGenFramebuffers(1, &m_fbo);
    glGenBuffers(1, &m_buffer);
    if (m_texture && m_fbo && m_buffer)
    {
      glBindTexture(GL_TEXTURE_2D, m_texture);
      glTexStorage2D(GL_TEXTURE_2D, 1, depth > 8 ? GL_RGB10_A2 : GL_RGBA8,
                     SCOPE_WIDTH, SCOPE_HEIGHT);
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fbo);
      glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_texture, 0);
      glBindBuffer(GL_PIXEL_PACK_BUFFER, m_buffer);
      glBufferData(GL_PIXEL_PACK_BUFFER, SCOPE_BYTES, nullptr, GL_STREAM_READ);
      if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
          glGetError() == GL_NO_ERROR)
        m_depth = depth;
    }
  }

  if (m_depth == depth)
  {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, draw);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fbo);
    const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (scissor)
      glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(region[0], region[1], region[0]+region[2], region[1]+region[3],
                      0, 0, SCOPE_WIDTH, SCOPE_HEIGHT, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (scissor)
      glEnable(GL_SCISSOR_TEST);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_fbo);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, m_buffer);
    for (unsigned i = 0; i < 4; ++i)
      glPixelStorei(packFields[i], i == 0 ? 4 : 0);

    GLint format = GL_RGBA;
    GLint type = GL_UNSIGNED_BYTE;
    if (depth > 8)
    {
      glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &format);
      glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &type);
    }
    if (format == GL_RGBA && type == (depth > 8 ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE))
    {
      glReadPixels(0, 0, SCOPE_WIDTH, SCOPE_HEIGHT, GL_RGBA, type, nullptr);
      if (glGetError() == GL_NO_ERROR)
        m_pending = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
  }

  glBindTexture(GL_TEXTURE_2D, texture);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, pack);
  for (unsigned i = 0; i < 4; ++i)
    glPixelStorei(packFields[i], packState[i]);
  glGetError();

  if (!m_pending)
    return;
  m_key = key;
  m_point = point;
  m_signal = signal;
  m_identical = passthrough;
  m_confirmed = false;
}

void NativeVideoAnalyzer::Presented(const KODI::RENDERING::CAPTURE::AnalyzerKey& key,
                                    uint64_t picture, bool accepted)
{
  if (m_key == key && m_point.picture == picture)
  {
    m_confirmed = accepted;
    if (accepted)
      m_point.seconds = std::chrono::duration<double>(
          KODI::RENDERING::CAPTURE::StudioVideoAnalyzer::Clock::now().time_since_epoch()).count();
    Collect();
  }
}

NativeDynamicPeak::~NativeDynamicPeak()
{
  Reset();
}

void NativeDynamicPeak::Reset()
{
  if (m_fence)
    glDeleteSync(m_fence);
  if (m_buffer)
    glDeleteBuffers(1, &m_buffer);
  m_fence = nullptr;
  m_buffer = 0;
  m_scene = {};
  m_generation = m_revision = m_serial = 0;
  m_cadence = m_width = m_height = 0;
  m_sample = m_unavailable = false;
}

float NativeDynamicPeak::Begin(uint64_t generation, uint64_t revision, uint64_t serial,
                               double pts, float adaptationSpeed)
{
  if (generation != m_generation || revision != m_revision || pts < m_pts)
    Reset();
  m_generation = generation;
  m_revision = revision;
  m_pts = pts;
  m_sample = m_serial != serial && m_cadence++ % 3 == 0;
  m_serial = serial;
  if (!m_fence || m_unavailable)
    return m_unavailable ? 0 : m_scene.mapped_nits;
  const auto status = glClientWaitSync(m_fence, 0, 0);
  if (status == GL_TIMEOUT_EXPIRED)
    return m_scene.mapped_nits;
  glDeleteSync(m_fence);
  m_fence = nullptr;
  if (status == GL_WAIT_FAILED)
  {
    m_unavailable = true;
    glGetError();
    return 0;
  }
  GLint previous{};
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, m_buffer);
  const size_t size = m_width * m_height * 4;
  if (const auto* data = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, size, GL_MAP_READ_BIT))
  {
    KODI::RENDERING::CAPTURE::ReadbackBuffer pixels;
    pixels.pixels = std::make_unique<uint8_t[]>(size);
    std::memcpy(pixels.pixels.get(), data, size);
    pixels.width = m_width;
    pixels.height = m_height;
    pixels.stride = m_width * 4;
    pixels.format = m_format;
    if (glUnmapBuffer(GL_PIXEL_PACK_BUFFER))
      DecodeNativeStudioPeak(pixels, m_signal, &m_scene, adaptationSpeed);
    else
      m_unavailable = true;
  }
  else
    m_unavailable = true;
  glBindBuffer(GL_PIXEL_PACK_BUFFER, previous);
  if (glGetError() != GL_NO_ERROR)
    m_unavailable = true;
  return m_unavailable ? 0 : m_scene.mapped_nits;
}

void NativeDynamicPeak::Queue(unsigned width, unsigned height, int bits, const NativePeakSignal& signal)
{
  if (!WantsSample())
    return;
  GLint type = GL_UNSIGNED_BYTE;
  if (bits > 8)
  {
    GLint format{};
    glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &format);
    glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &type);
    if (format != GL_RGBA || type != GL_UNSIGNED_INT_2_10_10_10_REV)
    {
      m_unavailable = true;
      return;
    }
  }
  if (!m_buffer)
    glGenBuffers(1, &m_buffer);
  if (!m_buffer)
  {
    m_unavailable = true;
    return;
  }
  glBindBuffer(GL_PIXEL_PACK_BUFFER, m_buffer);
  if (m_width != width || m_height != height)
    glBufferData(GL_PIXEL_PACK_BUFFER, width * height * 4, nullptr, GL_STREAM_READ);
  m_width = width;
  m_height = height;
  m_signal = signal;
  m_format = bits > 8 ? AV_PIX_FMT_X2BGR10LE : AV_PIX_FMT_RGBA;
  glReadPixels(0, 0, width, height, GL_RGBA, type, nullptr);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  if (glGetError() == GL_NO_ERROR)
    m_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  if (!m_fence)
    m_unavailable = true;
}
} // namespace CB1::ToneCurves
