/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "utils/Geometry.h"

#include <memory>

extern "C"
{
#include "dvbridge_gl_frame.h"
#include <libavutil/pixfmt.h>
}

class CDVMetadataBuffer;

// Stateless reconstruction per displayed eye. Kodi remains the owner of the
// output mode, the compositor, and the final HDMI commit.
class CP20GLESRenderer
{
public:
  CP20GLESRenderer();
  ~CP20GLESRenderer();

  bool Render(dvbridge_gl_layout layout,
              const dvbridge_gl_plane (&planes)[3],
              int width,
              int height,
              bool packed,
              const CRect& source,
              const CRect& destination,
              int outputWidth,
              int outputHeight,
              bool hdr,
              bool limited,
              AVChromaLocation chroma,
              const CDVMetadataBuffer& metadata);

private:
  struct State;
  std::unique_ptr<State> m_state;
};

namespace DVBRIDGE
{
// The inset crop is in coordinates relative to the copied eye texture.
struct P20EyeRegion
{
  int origin{};
  CRect crop;
  CRect destination;
};

inline P20EyeRegion P20Region(int eye, int eyeWidth, const CRect& source, const CRect& dest)
{
  const int origin = eye * eyeWidth;
  const float left = std::max(source.x1, static_cast<float>(origin));
  const float right = std::min(source.x2, static_cast<float>(origin + eyeWidth));
  if (right <= left || source.IsEmpty() || dest.IsEmpty())
    return {};
  const float scale = dest.Width() / source.Width();
  return {origin,
          CRect(left - origin, source.y1, right - origin, source.y2),
          CRect(dest.x1 + (left - source.x1) * scale, dest.y1,
                dest.x1 + (right - source.x1) * scale, dest.y2)};
}
} // namespace DVBRIDGE
