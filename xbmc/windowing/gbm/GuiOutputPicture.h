// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <cstdint>

struct dvbridge_gl_packer;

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
  bool Render(int width, int height, unsigned whiteNits, bool limited, unsigned framebuffer = 0, bool flip = false);
  bool RenderTVLed(int width, int height, unsigned whiteNits, bool limited);
  bool RestoreSDR(int width, int height);
  void Reset();

private:
  bool PrepareIntermediate(int width, int height);
  unsigned m_program{}, m_vao{}, m_input{}, m_sdrFB{}, m_pqTexture{}, m_pqFB{};
  dvbridge_gl_packer* m_packer{};
  std::array<uint32_t, 640> m_packets{};
  unsigned m_packetCount{}, m_packetWhite{};
  int m_pqWidth{}, m_pqHeight{};
  int m_width{}, m_height{};
  int m_inputRange{-1}, m_outputRange{-1}, m_white{-1}, m_flip{-1};
};
} // namespace KODI::WINDOWING::GBM
