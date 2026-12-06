/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace KODI::RENDERING::CAPTURE
{
struct AnalyzerKey
{
  uint64_t generation{}, stream{}, selection{}, curve{}, revision{};
  bool operator==(const AnalyzerKey&) const = default;
};

struct AnalyzerImage
{
  // Raster order, normalized to the active picture. Negative samples are missing.
  unsigned width{}, height{};
  std::vector<float> luminance;
  // One PQ RGB triplet per raster sample. Zero marks an absent sample.
  std::vector<uint32_t> pqRgb{};
};

inline unsigned EncodeStudioPq(float nits)
{
  const float v = std::pow(std::clamp(nits, 0.0f, 10000.0f) / 10000.0f, 0.1593017578125f);
  return static_cast<unsigned>(std::lround(1023.0f * std::pow(
      (0.8359375f + 18.8515625f * v) / (1.0f + 18.6875f * v), 78.84375f)));
}

inline uint32_t PackStudioRgb(unsigned red, unsigned green, unsigned blue)
{
  return 1u + (red | (green << 10) | (blue << 20));
}

struct AnalyzerScope
{
  static constexpr unsigned Bins = 64;
  static constexpr unsigned Columns = 64;
  static constexpr unsigned Levels = 80;
  std::array<unsigned, Bins> histogram{};
  std::array<uint16_t, Columns * Levels> waveform{};
  std::optional<std::array<std::array<uint16_t, Columns * Levels>, 3>> rgbWaveform;
  float peak{-1}, mean{-1};
};

inline AnalyzerScope AnalyzeStudioImage(const AnalyzerImage& image)
{
  AnalyzerScope scope;
  if (!image.width || !image.height || image.luminance.size() != image.width * image.height)
    return scope;

  double sum = 0;
  unsigned count = 0;
  const bool rgbAvailable = image.pqRgb.size() == image.luminance.size();
  for (unsigned i = 0; i < image.luminance.size(); ++i)
  {
    const float nits = image.luminance[i];
    if (!std::isfinite(nits) || nits < 0)
      continue;

    scope.peak = std::max(scope.peak, nits);
    sum += nits;
    ++count;
    // Keep signal black in its own bin. The others cover 0.001 to 10000 nits.
    const float normalized = (std::log10(std::max(nits, 0.001f)) + 3.0f) / 7.0f;
    const unsigned bin = nits == 0 ? 0 : 1 + std::min(62u, unsigned(normalized * 63));
    ++scope.histogram[bin];
    const unsigned column = (i % image.width) * AnalyzerScope::Columns / image.width;
    const auto cell = [column](unsigned pq) {
      return (pq * AnalyzerScope::Levels / 1024) * AnalyzerScope::Columns + column;
    };
    ++scope.waveform[cell(EncodeStudioPq(nits))];
    if (rgbAvailable && image.pqRgb[i])
    {
      if (!scope.rgbWaveform)
        scope.rgbWaveform.emplace();
      const uint32_t rgb = image.pqRgb[i] - 1u;
      for (unsigned channel = 0; channel < 3; ++channel)
        ++(*scope.rgbWaveform)[channel][cell((rgb >> (channel * 10)) & 1023u)];
    }
  }
  if (count)
    scope.mean = static_cast<float>(sum / count);
  return scope;
}

struct AnalyzerScopes
{
  std::optional<AnalyzerScope> input, output;
};

struct AnalyzerClipping
{
  unsigned width{}, height{}, valid{}, highlights{}, shadows{};
  std::string cells;
};

inline std::optional<AnalyzerClipping> CompareStudioImages(const AnalyzerImage& input,
                                                           const AnalyzerImage& output,
                                                           float target)
{
  const auto count = input.width * input.height;
  if (!input.width || !input.height || !std::isfinite(target) || target <= 0 ||
      input.width != output.width || input.height != output.height ||
      input.luminance.size() != count || output.luminance.size() != count)
    return {};

  AnalyzerClipping mask{input.width,input.height,0,0,0,std::string(count,'0')};
  const float high = target - std::max(0.005f, target * .0001f);
  for (unsigned i = 0; i < count; ++i)
  {
    const float from = input.luminance[i], to = output.luminance[i];
    if (!std::isfinite(from) || !std::isfinite(to) || from < 0 || to < 0)
      continue;

    ++mask.valid;
    const auto atLimit = [high](float nits) { return nits >= high ? '1' : nits <= .001f ? '2' : '0'; };
    const char limit = atLimit(to);
    if (limit == '0')
      continue;

    // Reaching a bound is expected. Evidence of collapse requires a
    // different source luminance at a nearby sample mapped to the same bound.
    const std::array<unsigned,4> neighbors{i % input.width ? i-1 : i,
        i % input.width + 1 < input.width ? i+1 : i, i >= input.width ? i-input.width : i,
        i+input.width < count ? i+input.width : i};
    for (const unsigned peer : neighbors)
    {
      const float otherFrom = input.luminance[peer], otherTo = output.luminance[peer];
      const float difference = std::max(limit == '2' ? .005f : .03f, from*.01f);
      if (peer != i && otherFrom >= 0 && otherTo >= 0 && std::isfinite(otherFrom) &&
          std::isfinite(otherTo) && std::abs(otherFrom-from) >= difference &&
          atLimit(otherTo) == limit && std::abs(otherTo-to) <= .002f)
      {
        mask.cells[i] = limit;
        if (limit == '1')
          ++mask.highlights;
        else
          ++mask.shadows;
        break;
      }
    }
  }
  return mask.valid ? std::optional{std::move(mask)} : std::nullopt;
}

struct AnalyzerPoint
{
  uint64_t picture{};
  double seconds{};
  float measuredPeak{-1}, outputPeak{-1}, dtmPeak{-1};
  uint64_t sequence{};
};

class StudioVideoAnalyzer
{
public:
  using Clock = std::chrono::steady_clock;

  struct Page
  {
    uint64_t sequence{};
    std::vector<AnalyzerPoint> history;
    std::optional<AnalyzerScopes> scope;
    std::optional<AnalyzerClipping> clipping;
  };

  bool Active(Clock::time_point now = Clock::now()) const
  {
    return now.time_since_epoch().count() < m_until.load(std::memory_order_relaxed);
  }

  Page Read(uint64_t since, Clock::time_point now, const AnalyzerKey& current,
            uint64_t picture = 0, bool freeze = false, bool latestScope = false)
  {
    std::unique_lock lock(m_mutex);
    m_until.store((now + std::chrono::milliseconds(750)).time_since_epoch().count(),
                  std::memory_order_relaxed);
    if (m_key != current)
    {
      m_key = current;
      m_history.clear();
      m_masks.clear();
      m_scopes.clear();
      m_scope.reset();
    }

    Page page;
    page.sequence = m_sequence;
    for (const auto& point : m_history)
      if (point.sequence > since)
        page.history.push_back(point);
    if (freeze)
    {
      for (const auto& [serial, scope] : m_scopes)
        if (serial == picture)
        {
          page.scope = scope;
          break;
        }
    }
    else if (latestScope || !page.history.empty())
      page.scope = m_scope;
    if (picture)
      for (const auto& [serial, mask] : m_masks)
        if (serial == picture)
        {
          page.clipping = mask;
          break;
        }
    return page;
  }

  void Publish(const AnalyzerKey& key,
               AnalyzerPoint point,
               std::optional<AnalyzerScopes> scope,
               Clock::time_point now = Clock::now(),
               std::optional<AnalyzerClipping> mask = {})
  {
    if (!Active(now) || !key.generation || !point.picture || !std::isfinite(point.seconds))
      return;

    std::unique_lock lock(m_mutex);
    if (m_key != key || !Active(now) ||
        (!m_history.empty() && point.picture <= m_history.back().picture))
      return;

    point.sequence = ++m_sequence;
    m_history.push_back(point);
    if (m_history.size() > 360)
      m_history.pop_front();
    if (scope)
    {
      m_scopes.emplace_back(point.picture, *scope);
      if (m_scopes.size() > 96)
        m_scopes.pop_front();
    }
    m_scope = std::move(scope);
    if (mask)
    {
      m_masks.emplace_back(point.picture, std::move(*mask));
      if (m_masks.size() > 96)
        m_masks.pop_front();
    }
  }

  void Reset()
  {
    std::unique_lock lock(m_mutex);
    m_until.store(0, std::memory_order_relaxed);
    m_history.clear();
    m_masks.clear();
    m_scopes.clear();
    m_key = {};
    m_scope.reset();
  }

private:
  std::atomic<Clock::duration::rep> m_until{};
  std::mutex m_mutex;
  AnalyzerKey m_key;
  uint64_t m_sequence{};
  std::deque<AnalyzerPoint> m_history;
  std::deque<std::pair<uint64_t,AnalyzerClipping>> m_masks;
  std::deque<std::pair<uint64_t,AnalyzerScopes>> m_scopes;
  std::optional<AnalyzerScopes> m_scope;
};

inline StudioVideoAnalyzer& VideoAnalyzer()
{
  static StudioVideoAnalyzer analyzer;
  return analyzer;
}
} // namespace KODI::RENDERING::CAPTURE
