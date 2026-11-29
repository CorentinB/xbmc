/*
 *  Copyright (C) Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <optional>
#include <string>
#include <utility>

namespace KODI::WINDOWING::GBM
{
// The platform arms the handoff before stopping Kodi and claims it before starting
// Kodi again. No state is reused across unrelated launches or after a reboot.
inline bool SaveExternalDepth(const std::filesystem::path& path,
                              const std::string& sink,
                              uint64_t ceiling)
{
  if (path.empty() || sink.empty() || ceiling <= 8)
    return false;

  std::ifstream input(path);
  std::string phase, invocation;
  if (!(input >> phase >> invocation) || phase != "armed")
    return false;
  input.close();

  const auto temporary = path.string() + ".tmp";
  std::ofstream output(temporary);
  output << "ready " << invocation << '\n' << std::quoted(sink) << ' ' << ceiling << '\n';
  output.close();
  if (!output)
    return false;

  std::error_code error;
  std::filesystem::rename(temporary, path, error);
  return !error;
}

inline std::optional<uint64_t> TakeExternalDepth(const std::filesystem::path& path,
                                                 const std::string& sink,
                                                 uint64_t current,
                                                 std::pair<uint64_t, uint64_t> limits)
{
  if (path.empty())
    return {};

  const auto claimed = path.string() + ".return";
  std::ifstream input(claimed);
  if (!input)
    return {};

  std::error_code error;
  if (!std::filesystem::remove(claimed, error) || error)
    return {};

  std::string phase, invocation, previousSink, extra;
  uint64_t ceiling{};
  if (!(input >> phase >> invocation >> std::quoted(previousSink) >> ceiling) ||
      (input >> extra) || phase != "ready" || sink.empty() || previousSink != sink ||
      current != 8 || ceiling <= current || ceiling < limits.first || ceiling > limits.second)
    return {};

  return ceiling;
}
} // namespace KODI::WINDOWING::GBM
