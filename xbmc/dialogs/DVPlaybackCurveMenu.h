/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "input/actions/ActionIDs.h"

#include <cstdint>

namespace CB1::ToneCurves
{
enum class QuickSwitchPage { None, Circuits, Curves };

constexpr QuickSwitchPage QuickSwitchNavigation(bool inCurves, bool hasCurves, int action)
{
  if (inCurves && (action == ACTION_MOVE_LEFT || action == ACTION_NAV_BACK))
    return QuickSwitchPage::Circuits;
  if (!inCurves && hasCurves && action == ACTION_MOVE_RIGHT)
    return QuickSwitchPage::Curves;
  return QuickSwitchPage::None;
}

constexpr bool CurveMenuCurrent(uint64_t opened, uint64_t current)
{
  return opened != 0 && opened == current;
}
}
