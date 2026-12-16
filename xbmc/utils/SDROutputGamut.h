/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

namespace KODI::UTILS
{
enum class SDROutputGamut
{
  Auto = 0,
  BT2020 = 1,
  BT709 = 2,
};

constexpr bool WantsSDRBT2020(SDROutputGamut preference, bool nativeBT2020)
{
  return preference == SDROutputGamut::BT2020 ||
         (preference == SDROutputGamut::Auto && nativeBT2020);
}
} // namespace KODI::UTILS
