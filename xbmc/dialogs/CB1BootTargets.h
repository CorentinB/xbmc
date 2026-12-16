/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string_view>

namespace CB1::BootTargets
{
bool Available();
bool ValidTarget(std::string_view target);
nlohmann::json List();
nlohmann::json Restart(std::string_view target);
void OpenDialog();
}
