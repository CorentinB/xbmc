// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace KODI::WINDOWING::GBM
{
class CGuiOutputPicture
{
public:
  ~CGuiOutputPicture();
  CGuiOutputPicture() = default;
  CGuiOutputPicture(const CGuiOutputPicture&) = delete;
  CGuiOutputPicture& operator=(const CGuiOutputPicture&) = delete;

  bool Prepare(bool gles);
  bool Render(int width, int height, unsigned whiteNits, bool limited, unsigned framebuffer = 0);
  void Reset();

private:
  unsigned m_program{}, m_vao{}, m_input{};
  int m_width{}, m_height{};
  int m_inputRange{-1}, m_outputRange{-1}, m_white{-1};
};
} // namespace KODI::WINDOWING::GBM
