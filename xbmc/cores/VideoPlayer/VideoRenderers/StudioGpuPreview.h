/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "rendering/capture/CaptureReadback.h"
#include "system_gl.h"

#include <algorithm>

extern "C"
{
#include <libplacebo/dispatch.h>
#include <libplacebo/opengl.h>
#include <libplacebo/shaders/colorspace.h>
#include <libplacebo/shaders/custom.h>
}

class StudioGpuPreview
{
public:
  explicit StudioGpuPreview(pl_gpu gpu) : m_gpu(gpu), m_dispatch(pl_dispatch_create(nullptr, gpu)) {}

  ~StudioGpuPreview()
  {
    pl_shader_obj_destroy(&m_map);
    pl_dispatch_destroy(&m_dispatch);
    pl_tex_destroy(m_gpu, &m_srgb);
    pl_tex_destroy(m_gpu, &m_carrier);
  }

  bool Read(unsigned source, int width, int height, unsigned maxWidth, unsigned maxHeight,
            const float nonLinear[12], const float linear[9],
            KODI::RENDERING::CAPTURE::ReadbackBuffer& out)
  {
    if (!m_dispatch || width < 2 || height < 1 || !maxWidth || !maxHeight)
      return false;
    const double scale = std::min({1.0, double(maxWidth) / width, double(maxHeight) / height});
    const int w = int(width * scale) & ~1;
    const int h = std::max(1, int(height * scale));
    // Reuse the exact two-blit carrier sampling used by the CPU preview.
    if (!w || (width != w && width % (2 * w) != 0))
      return false;

    const pl_fmt format = pl_find_fmt(m_gpu, PL_FMT_UNORM, 4, 8, 8,
        static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE));
    if (!format)
      return false;
    pl_tex_params params{};
    params.w = w;
    params.h = h;
    params.format = format;
    params.sampleable = true;
    params.renderable = true;
    if (!pl_tex_recreate(m_gpu, &m_carrier, &params) || !pl_tex_recreate(m_gpu, &m_srgb, &params))
      return false;
    GLuint packedFbo = 0, previewFbo = 0;
    pl_opengl_unwrap(m_gpu, m_carrier, nullptr, nullptr, &packedFbo);
    pl_opengl_unwrap(m_gpu, m_srgb, nullptr, nullptr, &previewFbo);
    if (!packedFbo || !previewFbo)
      return false;

    GLint read = 0, draw = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (scissor)
      glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, packedFbo);
    const bool splitPairs = width != w;
    if (splitPairs)
    {
      for (int side = 0; side < 2; ++side)
        glBlitFramebuffer(1 + side, 0, width + side, height,
                          side * w / 2, 0, (side + 1) * w / 2, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    else
      glBlitFramebuffer(0, 0, width, height, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    const bool converted = glGetError() == GL_NO_ERROR && Map(w, h, splitPairs, nonLinear, linear);
    bool ok = false;
    if (converted)
    {
      glBindFramebuffer(GL_READ_FRAMEBUFFER, previewFbo);
      ok = KODI::RENDERING::CAPTURE::ReadFramebufferRegion(0, 0, w, h, 8, true, out);
      if (ok)
        out.studioSrgb = true;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    if (scissor)
      glEnable(GL_SCISSOR_TEST);
    return ok;
  }

private:
  bool Map(int w, int h, bool splitPairs, const float nonLinear[12], const float linear[9])
  {
    const int split = splitPairs ? w / 2 : 0;
    const pl_shader_var vars[] = {
        {pl_var_vec4("nonlinear0"), nonLinear, true},
        {pl_var_vec4("nonlinear1"), nonLinear + 4, true},
        {pl_var_vec4("nonlinear2"), nonLinear + 8, true},
        {pl_var_vec3("linear0"), linear, true},
        {pl_var_vec3("linear1"), linear + 3, true},
        {pl_var_vec3("linear2"), linear + 6, true},
        {pl_var_int("split"), &split, true},
    };
    pl_shader_desc carrier{};
    carrier.desc.name = "carrier";
    carrier.desc.type = PL_DESC_SAMPLED_TEX;
    carrier.binding.object = m_carrier;
    carrier.binding.address_mode = PL_TEX_ADDRESS_CLAMP;
    carrier.binding.sample_mode = PL_TEX_SAMPLE_NEAREST;
    pl_custom_shader decode{};
    decode.header = R"(
vec3 previewEotf(vec3 q) {
  q = pow(max(q, vec3(0.0)), vec3(32.0 / 2523.0));
  return pow(max(q - 3424.0 / 4096.0, vec3(0.0)) /
             (2413.0 / 128.0 - 2392.0 / 128.0 * q), vec3(16384.0 / 2610.0));
}
vec3 previewOetf(vec3 n) {
  n = pow(clamp(n, 0.0, 1.0), vec3(2610.0 / 16384.0));
  return pow((3424.0 / 4096.0 + 2413.0 / 128.0 * n) /
             (1.0 + 2392.0 / 128.0 * n), vec3(2523.0 / 32.0));
}
)";
    decode.description = "Studio carrier decode";
    decode.body = R"(
ivec2 cell = ivec2(gl_FragCoord.xy);
int pair = cell.x / 2;
int left = split > 0 ? pair : 2 * pair;
int right = split > 0 ? pair + split : left + 1;
uvec3 a = uvec3(round(255.0 * texelFetch(carrier, ivec2(left, cell.y), 0).rgb));
uvec3 b = uvec3(round(255.0 * texelFetch(carrier, ivec2(right, cell.y), 0).rgb));
uvec3 own = (cell.x & 1) == 0 ? a : b;
vec4 ycc = vec4(vec3((own.g << 4) | (own.b & 15u), (a.r << 4) | (a.b >> 4),
                     (b.r << 4) | (b.b >> 4)) / 4096.0, 1.0);
vec3 light = previewEotf(vec3(dot(nonlinear0, ycc), dot(nonlinear1, ycc), dot(nonlinear2, ycc)));
color = vec4(previewOetf(vec3(dot(linear0, light), dot(linear1, light), dot(linear2, light))), 1.0);
)";
    decode.input = PL_SHADER_SIG_NONE;
    decode.output = PL_SHADER_SIG_COLOR;
    decode.descriptors = &carrier;
    decode.num_descriptors = 1;
    decode.variables = vars;
    decode.num_variables = sizeof(vars) / sizeof(vars[0]);
    decode.output_w = w;
    decode.output_h = h;
    pl_dispatch_reset_frame(m_dispatch);
    auto shader = pl_dispatch_begin(m_dispatch);
    if (!pl_shader_custom(shader, &decode))
    {
      pl_dispatch_abort(m_dispatch, &shader);
      return false;
    }
    auto src = pl_color_space_hdr10;
    src.hdr.max_luma = 1000.0f;
    auto dst = pl_color_space_srgb;
    dst.hdr.max_luma = 100.0f;
    pl_shader_color_map(shader, &pl_color_map_default_params, src, dst, &m_map, false);
    pl_dispatch_params pass{};
    pass.shader = &shader;
    pass.target = m_srgb;
    return pl_dispatch_finish(m_dispatch, &pass);
  }

  pl_gpu m_gpu{};
  pl_dispatch m_dispatch{};
  pl_tex m_carrier{};
  pl_tex m_srgb{};
  pl_shader_obj m_map{};
};
