/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <cstdint>

namespace DVBRIDGE
{
struct HDR10AIMemory
{
  static constexpr uint64_t Reserve = 512ULL * 1024 * 1024;

  // Keep the complete lookahead or use the native pool. The estimate includes
  // the native decode surfaces and leaves room for the GUI, audio and analysis.
  static bool Admit(unsigned nativeCount, unsigned requestedCount, uint64_t surfaceBytes,
                    uint64_t available)
  {
    if (requestedCount <= nativeCount)
      return true;
    if (!surfaceBytes || surfaceBytes > available / requestedCount)
      return false;
    const uint64_t pool = surfaceBytes * requestedCount;
    return available - pool >= std::max(Reserve, pool / 4);
  }
};
}
