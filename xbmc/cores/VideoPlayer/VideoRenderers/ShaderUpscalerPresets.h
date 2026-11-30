/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "UpscalerSettings.h"
#include "filesystem/File.h"
#include "utils/log.h"

extern "C"
{
#include <libplacebo/renderer.h>
#include <libplacebo/shaders/custom.h>
}

#include <array>
#include <atomic>
#include <iterator>
#include <span>
#include <vector>

namespace KODI::VIDEO::UPSCALER
{
inline void DestroyHooks(std::vector<const pl_hook*>& hooks)
{
  for (auto* hook : hooks)
    pl_mpv_user_shader_destroy(&hook);
  hooks.clear();
}

inline pl_log ExternalBackendLog(std::atomic<unsigned>& messages)
{
  pl_log_params logging{};
  logging.log_level = PL_LOG_WARN;
  logging.log_priv = &messages;
  logging.log_cb = [](void* priv, pl_log_level level, const char* message)
  {
    try
    {
      const std::string_view detail = message ? message : "";
      // libplacebo logs shader source line-by-line with a leading line number.
      if (detail.empty() || detail.starts_with('[') ||
          static_cast<std::atomic<unsigned>*>(priv)->fetch_add(1, std::memory_order_relaxed) >= 8)
        return;
      const auto length = std::min<size_t>(detail.find_first_of("\r\n"), 768);
      CLog::Log(LOGWARNING, "External upscaler backend level={}: {}",
                static_cast<int>(level), detail.substr(0, length));
    }
    catch (...)
    {
    }
  };
  return pl_log_create(PL_API_VER, &logging);
}

inline bool LoadExternalHooks(pl_gpu gpu,
                              const ExternalRequest& request,
                              std::vector<const pl_hook*>& hooks,
                              ExternalPasses& passes)
{
  const auto source = GenerateExternalShader(
      request, gpu->limits.max_tex_2d_dim,
      std::min(gpu->limits.max_ssbo_size, gpu->limits.max_buf_size));
  if (!passes.Load(source))
    return false;
  const pl_hook* hook = pl_mpv_user_shader_parse(gpu, source.data(), source.size());
  if (!hook || hook->stages != PL_HOOK_LUMA_INPUT)
  {
    if (hook)
      pl_mpv_user_shader_destroy(&hook);
    return false;
  }
  hooks.push_back(hook);
  return true;
}

inline void ObserveExternalPasses(void* priv, const pl_render_info* info)
{
  if (!info || !info->pass || !info->pass->shader)
    return;
  auto& passes = *static_cast<ExternalPasses*>(priv);
  const auto shader = info->pass->shader;
  for (int i = 0; i < shader->num_steps; ++i)
    if (shader->steps[i])
      passes.Record(shader->steps[i]);
}

inline bool LoadHooks(pl_gpu gpu, int method, std::vector<const pl_hook*>& hooks, bool master = false)
{
  constexpr std::array fsr{"FSRCNNX_x2_8-0-4-1.glsl"};
  constexpr std::array anime{"Anime4K_Clamp_Highlights.glsl", "Anime4K_Restore_CNN_M.glsl",
      "Anime4K_Upscale_CNN_x2_M.glsl", "Anime4K_AutoDownscalePre_x2.glsl",
      "Anime4K_AutoDownscalePre_x4.glsl", "Anime4K_Upscale_CNN_x2_S.glsl"};
  const auto files = method == VS_SCALINGMETHOD_FSRCNNX ? std::span<const char* const>{fsr}
                                                       : std::span<const char* const>{anime};
  for (const std::string_view name : files)
  {
    XFILE::CFileStream file;
    if (!file.Open("special://xbmc/system/shaders/cb1/" + std::string{name}))
      return false;
    std::string source{std::istreambuf_iterator<char>(file), {}};
    if (master && (method == VS_SCALINGMETHOD_FSRCNNX || name == anime[2]))
    {
      // The final fit already established that this is an enlargement. The model works at
      // 2x internally; libplacebo resamples its result to the requested rectangle.
      constexpr std::string_view when = "//!WHEN";
      for (auto pos = source.find(when); pos != std::string::npos;
           pos = source.find(when, pos + when.size()))
        source.replace(pos + when.size(), source.find('\n', pos) - pos - when.size(), " 1");
    }
    if (master && name == anime[0])
    {
      constexpr std::string_view bt601 = "0.299, 0.587, 0.114";
      constexpr std::string_view bt2020 = "0.2627, 0.6780, 0.0593";
      for (auto pos = source.find(bt601); pos != std::string::npos;
           pos = source.find(bt601, pos))
        source.replace(pos, bt601.size(), bt2020);
    }
    const pl_hook* hook = pl_mpv_user_shader_parse(gpu, source.data(), source.size());
    if (!hook)
      return false;
    hooks.push_back(hook);
  }
  return true;
}
} // namespace KODI::VIDEO::UPSCALER
