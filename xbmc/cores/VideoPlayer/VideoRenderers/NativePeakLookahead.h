/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <string_view>

namespace CB1::ToneCurves
{
constexpr unsigned MAX_PEAK_LOOKAHEAD = 6;

inline unsigned ParsePeakLookahead(const char* setting)
{
  if (!setting)
    return 2;
  const std::string_view value = setting;
  if (value == "2")
    return 2;
  if (value == "4")
    return 4;
  if (value == "6")
    return 6;
  return 0;
}

inline unsigned PeakLookaheadDepth()
{
  static const unsigned depth = ParsePeakLookahead(std::getenv("CB1_DTM_LOOKAHEAD_FRAMES"));
  return depth;
}

inline bool UsePeakLookahead(bool requested, bool eligible, unsigned depth)
{
  return requested && eligible && depth > 0;
}

inline bool UseCausalPeakSample(bool lookahead, bool exact, uint64_t serial, uint64_t lastExact)
{
  return !lookahead || (!exact && serial > lastExact);
}

inline bool TracePeakLookahead()
{
  static const bool trace = []
  {
    const char* value = std::getenv("CB1_DTM_LOOKAHEAD_TRACE");
    return value && std::string_view(value) == "1";
  }();
  return trace;
}

inline int PeakLookaheadSlot(const std::deque<int>& queued, unsigned depth)
{
  const size_t lead = std::min<size_t>(queued.size(), depth);
  return lead >= 2 ? queued[lead - 1] : -1;
}

struct PeakFrame
{
  uint64_t serial{};
  double pts{};
  bool operator==(const PeakFrame&) const = default;
};

inline bool FuturePeakFrame(PeakFrame presented, PeakFrame queued)
{
  return presented.serial && queued.serial > presented.serial && queued.pts > presented.pts;
}

inline bool IsIsolatedPeak(float previous, float current, float next)
{
  // Histogram bins are eighths of a stop. A single bright frame can map
  // with its own peak without changing the state used for the next scene.
  return current - previous >= 16 && current - next >= 16 &&
         std::abs(previous - next) <= 8;
}
} // namespace CB1::ToneCurves
