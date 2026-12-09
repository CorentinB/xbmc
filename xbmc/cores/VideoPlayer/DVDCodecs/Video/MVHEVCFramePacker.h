/*
 *  Copyright (C) 2026 Team Kodi
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

extern "C"
{
#include <libavutil/frame.h>
}

// Packs exactly one access unit. A base view with no matching eye is duplicated.
class CMVHEVCFramePacker
{
public:
  ~CMVHEVCFramePacker();

  CMVHEVCFramePacker() = default;
  CMVHEVCFramePacker(const CMVHEVCFramePacker&) = delete;
  CMVHEVCFramePacker& operator=(const CMVHEVCFramePacker&) = delete;

  // Returns 1 for a picture, 0 while waiting, or a negative FFmpeg error.
  // Takes the decoded reference in every case.
  int Push(AVFrame* decoded, AVFrame* output, int baseView, bool baseOnRight);
  int Drain(AVFrame* output, bool baseOnRight);
  void Reset();

private:
  AVFrame* m_base{};
  int m_firstView{-1};
};
