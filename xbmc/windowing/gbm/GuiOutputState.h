// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>

namespace KODI::WINDOWING::GBM
{
enum class GuiOutputFormat { SDR, HDR10, TVLed, PlayerLed, PlayerLedPacked12 };

constexpr bool IsGuiPlayerLed(GuiOutputFormat format)
{
  return format == GuiOutputFormat::PlayerLed || format == GuiOutputFormat::PlayerLedPacked12;
}

constexpr bool HasAdjustableGuiWhite(GuiOutputFormat format)
{
  return format == GuiOutputFormat::TVLed || IsGuiPlayerLed(format);
}

constexpr int GuiOutputLabelId(GuiOutputFormat format)
{
  return format == GuiOutputFormat::PlayerLedPacked12 ? 43921 : 43902 + static_cast<int>(format);
}

inline constexpr auto GUI_OUTPUT_FORMAT = "dvbridge.guioutput";
inline constexpr auto GUI_OUTPUT_WHITE = "dvbridge.guiwhite";

struct GuiOutputChoice
{
  GuiOutputFormat format{GuiOutputFormat::SDR};
  unsigned whiteNits{100};
  bool operator==(const GuiOutputChoice&) const = default;
};

struct GuiOutputDisplay
{
  uint32_t connector{};
  uint64_t edid{};
  std::array<uint32_t, 11> timing{};
  unsigned profile{};
  bool operator==(const GuiOutputDisplay&) const = default;
  explicit operator bool() const { return connector && timing.front(); }
};

class CGuiOutputState
{
public:
  using Clock = std::chrono::steady_clock;

  struct Preview
  {
    uint32_t token;
    GuiOutputDisplay display;
    GuiOutputChoice choice;
    uint64_t opening;
    Clock::time_point deadline;
    bool presented{false};
  };

  static bool Valid(GuiOutputChoice choice)
  {
    return static_cast<unsigned>(choice.format) <= static_cast<unsigned>(GuiOutputFormat::PlayerLedPacked12) &&
           choice.whiteNits >= 80 && choice.whiteNits <= 150;
  }

  static GuiOutputChoice Normalize(GuiOutputChoice choice)
  {
    if (choice.format == GuiOutputFormat::SDR)
      choice.whiteNits = 100;
    else if (choice.format == GuiOutputFormat::HDR10)
      choice.whiteNits = 200;
    return choice;
  }

  bool Start(GuiOutputChoice choice, GuiOutputDisplay display, uint64_t opening,
             Clock::time_point now)
  {
    if (m_preview || !display || !Valid(choice))
      return false;
    if (++m_nextToken == 0)
      ++m_nextToken;
    m_preview = Preview{m_nextToken, display, choice, opening, now + std::chrono::seconds(5)};
    return true;
  }

  bool Tick(GuiOutputDisplay display, uint64_t opening, bool video, Clock::time_point now)
  {
    if (!m_preview || (!video && m_preview->display == display && m_preview->opening == opening &&
                       now < m_preview->deadline))
      return false;
    m_preview.reset();
    return true;
  }

  void Presented(GuiOutputChoice choice, Clock::time_point now)
  {
    if (m_preview && !m_preview->presented && Normalize(m_preview->choice) == choice)
    {
      m_preview->presented = true;
      m_preview->deadline = now + std::chrono::seconds(15);
    }
  }

  bool Finish(uint32_t token, bool keep)
  {
    if (!m_preview || m_preview->token != token || (keep && !m_preview->presented))
      return false;
    m_preview.reset();
    return true;
  }

  const std::optional<Preview>& Trial() const { return m_preview; }

private:
  std::optional<Preview> m_preview;
  uint32_t m_nextToken{};
};
} // namespace KODI::WINDOWING::GBM
