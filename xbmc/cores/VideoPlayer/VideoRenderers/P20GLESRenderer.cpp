/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "P20GLESRenderer.h"

#include "cores/VideoPlayer/DVDCodecs/Video/DVMetadataBuffer.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#include <algorithm>
#include <array>
#include <cstring>

extern "C"
{
#include "dvbridge_placebo.h"
#include <libplacebo/opengl.h>
#include <libplacebo/renderer.h>
}

namespace
{
// Hades 9286 copies an eye to its own textures so spatial filtering cannot
// sample the opposite eye across the packed frame's seam.
using CopyImageFn = void(GL_APIENTRYP)(GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint,
                                      GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei);

CopyImageFn CopyImageFunction()
{
  GLint major = 0, minor = 0;
  glGetIntegerv(GL_MAJOR_VERSION, &major);
  glGetIntegerv(GL_MINOR_VERSION, &minor);
  if (major > 3 || (major == 3 && minor >= 2))
  {
    if (auto func = eglGetProcAddress("glCopyImageSubData"))
      return reinterpret_cast<CopyImageFn>(func);
  }
  GLint count = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &count);
  for (GLint i = 0; i < count; ++i)
  {
    const auto* ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, i));
    if (ext && std::strcmp(ext, "GL_EXT_copy_image") == 0)
      return reinterpret_cast<CopyImageFn>(eglGetProcAddress("glCopyImageSubDataEXT"));
    if (ext && std::strcmp(ext, "GL_OES_copy_image") == 0)
      return reinterpret_cast<CopyImageFn>(eglGetProcAddress("glCopyImageSubDataOES"));
  }
  return nullptr;
}

struct GLBindings
{
  GLint draw{}, read{}, viewport[4]{}, scissor[4]{}, activeTexture{}, texture{};
  GLboolean scissorEnabled{}, blendEnabled{}, colorMask[4]{};

  GLBindings()
  {
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
    blendEnabled = glIsEnabled(GL_BLEND);
    glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
  }

  ~GLBindings()
  {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
    (scissorEnabled ? glEnable : glDisable)(GL_SCISSOR_TEST);
    (blendEnabled ? glEnable : glDisable)(GL_BLEND);
    glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
    glActiveTexture(activeTexture);
    glBindTexture(GL_TEXTURE_2D, texture);
  }
};

bool ClipRegion(DVBRIDGE::P20EyeRegion& eye, const CRect& clip)
{
  const CRect dst = eye.destination;
  eye.destination.Intersect(clip);
  if (eye.destination.IsEmpty())
    return false;
  const float x = eye.crop.Width() / dst.Width();
  const float y = eye.crop.Height() / dst.Height();
  eye.crop.x1 += (eye.destination.x1 - dst.x1) * x;
  eye.crop.x2 += (eye.destination.x2 - dst.x2) * x;
  eye.crop.y1 += (eye.destination.y1 - dst.y1) * y;
  eye.crop.y2 += (eye.destination.y2 - dst.y2) * y;
  return true;
}
} // namespace

struct CP20GLESRenderer::State
{
  pl_opengl gl{};
  pl_renderer renderer{};
  CopyImageFn copy{};
  GLuint eyes[3]{};
  std::array<int, 3> shape{};

  ~State()
  {
    glDeleteTextures(3, eyes);
    if (renderer)
      pl_renderer_destroy(&renderer);
    if (gl)
      pl_opengl_destroy(&gl);
  }

  bool Initialize()
  {
    if (renderer)
      return true;
    if (gl)
      return false;
    pl_opengl_params params{};
    params.get_proc_addr =
        reinterpret_cast<pl_voidfunc_t (*)(const char*)>(eglGetProcAddress);
    params.egl_display = eglGetCurrentDisplay();
    params.egl_context = eglGetCurrentContext();
    params.allow_software = true;
    gl = pl_opengl_create(nullptr, &params);
    if (!gl)
      return false;
    copy = CopyImageFunction();
    renderer = pl_renderer_create(nullptr, gl->gpu);
    return renderer != nullptr;
  }

  bool CopyEye(dvbridge_gl_layout layout,
               const dvbridge_gl_plane (&source)[3],
               int origin,
               int width,
               int height,
               dvbridge_gl_plane (&target)[3])
  {
    if (!copy || (layout == DVBRIDGE_YUV420P10 && ((origin | width | height) & 1)))
      return false;
    const std::array dimensions{width, height, static_cast<int>(layout)};
    const bool reset = shape != dimensions;
    if (reset)
    {
      glDeleteTextures(3, eyes);
      glGenTextures(3, eyes);
      shape = dimensions;
    }
    for (unsigned i = 0; i < 3; ++i)
    {
      const int sub = i && layout == DVBRIDGE_YUV420P10 ? 2 : 1;
      const int w = width / sub;
      const int h = height / sub;
      if (!eyes[i] || !source[i].texture || origin / sub + w > source[i].width ||
          h > source[i].height)
        return false;
      if (reset)
      {
        glBindTexture(GL_TEXTURE_2D, eyes[i]);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_R16_EXT, w, h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      }
      copy(source[i].texture, GL_TEXTURE_2D, 0, origin / sub, 0, 0, eyes[i],
           GL_TEXTURE_2D, 0, 0, 0, 0, w, h, 1);
      target[i] = {eyes[i], w, h};
    }
    if (glGetError() == GL_NO_ERROR)
      return true;
    shape = {};
    return false;
  }
};

CP20GLESRenderer::CP20GLESRenderer() : m_state(std::make_unique<State>()) {}
CP20GLESRenderer::~CP20GLESRenderer() = default;

bool CP20GLESRenderer::Render(dvbridge_gl_layout layout,
                             const dvbridge_gl_plane (&planes)[3],
                             int width,
                             int height,
                             bool packed,
                             const CRect& source,
                             const CRect& destination,
                             int outputWidth,
                             int outputHeight,
                             bool hdr,
                             bool limited,
                             AVChromaLocation chroma,
                             const CDVMetadataBuffer& metadata)
{
  if ((layout != DVBRIDGE_YUV420P10 && layout != DVBRIDGE_YUV444P10) ||
      width <= 0 || height <= 0 || (packed && (width & 1)) ||
      outputWidth <= 0 || outputHeight <= 0)
    return false;

  const int eyeWidth = packed ? width / 2 : width;
  if (eyeWidth > 3840 || height > 2160)
    return false;

  dvbridge_color color{};
  if (!dvbridge_map_color(&color, metadata.Data(), metadata.Size(), false))
    return false;

  GLBindings original;
  if (!std::all_of(std::begin(original.colorMask), std::end(original.colorMask),
                   [](GLboolean channel) { return channel == GL_TRUE; }))
    return false;
  if (!m_state->Initialize())
    return false;

  GLint redBits = 0;
  glGetIntegerv(GL_RED_BITS, &redBits);
  if (hdr && redBits < 10)
    return false;

  const GLenum outputFormat =
      redBits == 16 ? GL_RGBA16F : redBits == 10 ? GL_RGB10_A2 : redBits == 8 ? GL_RGBA8 : 0;
  if (!outputFormat)
    return false;

  const pl_gpu gpu = m_state->gl->gpu;
  pl_opengl_wrap_params wrap{};
  wrap.framebuffer = original.draw;
  wrap.width = outputWidth;
  wrap.height = outputHeight;
  wrap.iformat = outputFormat;
  pl_tex target = pl_opengl_wrap(gpu, &wrap);
  if (!target)
    return false;

  CRect clip(0, 0, outputWidth, outputHeight);
  if (original.scissorEnabled)
  {
    const auto* s = original.scissor;
    clip.Intersect(CRect(s[0], outputHeight - s[1] - s[3],
                         s[0] + s[2], outputHeight - s[1]));
  }

  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  auto params = pl_render_default_params;
  params.border = PL_CLEAR_SKIP;
  params.frame_mixer = nullptr;
  params.peak_detect_params = nullptr;
  params.skip_caching_single_frame = true;
  params.upscaler = &pl_filter_bilinear;
  params.downscaler = &pl_filter_bilinear;

  pl_frame output{};
  output.num_planes = 1;
  output.planes[0].texture = target;
  output.planes[0].flipped = true;
  output.planes[0].components = 4;
  for (int c = 0; c < 4; ++c)
    output.planes[0].component_mapping[c] = c;
  output.repr = pl_color_repr_rgb;
  output.repr.levels = limited ? PL_COLOR_LEVELS_LIMITED : PL_COLOR_LEVELS_FULL;
  output.color = hdr ? pl_color_space_hdr10 : pl_color_space_bt709;
  if (hdr)
    dvbridge_hdr10_target(&output.color, metadata.Data(), metadata.Size());

  bool ok = true;
  for (int eye = 0; eye < (packed ? 2 : 1) && ok; ++eye)
  {
    auto region = DVBRIDGE::P20Region(eye, eyeWidth, source, destination);
    if (!ClipRegion(region, clip))
      continue;

    dvbridge_gl_plane isolated[3]{};
    if (packed && !m_state->CopyEye(layout, planes, region.origin, eyeWidth, height, isolated))
    {
      ok = false;
      break;
    }

    dvbridge_gl_frame input{};
    if (!dvbridge_gl_frame_import(&input, gpu, layout, eyeWidth, height, packed ? isolated : planes))
    {
      ok = false;
      break;
    }
    const auto bits = input.frame.repr.bits;
    input.frame.repr = color.repr;
    input.frame.repr.bits = bits;
    input.frame.color = color.color;
    pl_frame_set_chroma_location(&input.frame, dvbridge_map_chroma(chroma));
    input.frame.crop = {region.crop.x1, region.crop.y1, region.crop.x2, region.crop.y2};
    const auto& dst = region.destination;
    output.crop = {dst.x1, dst.y1, dst.x2, dst.y2};
    ok = pl_render_image(m_state->renderer, &input.frame, &output, &params);
    dvbridge_gl_frame_release(&input);
  }
  pl_tex_destroy(gpu, &target);
  return ok;
}
