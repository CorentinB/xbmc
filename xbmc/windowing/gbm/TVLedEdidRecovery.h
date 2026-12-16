/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <vector>

namespace KODI::WINDOWING::GBM
{
class CTVLedEdidRecovery
{
public:
  struct Owner
  {
    uint64_t stream{};
    uint64_t policy{};
    uint64_t generation{};
    bool operator==(const Owner&) const = default;
  };

  enum class Cause { RejectedTest, Committed, Handoff, Paused, Resuming };
  enum class Result { Waiting, Ready, Failed };

  void Track(Owner owner, uint32_t connector, uint64_t blob,
             const std::vector<uint8_t>& edid, uint64_t now)
  {
    if (Matches(owner) || !owner.stream || !connector || !blob || edid.empty())
      return;

    if (m_connector != connector || m_edid != edid)
    {
      m_handoffUntil = 0;
      m_lastPresentedGeneration = 0;
    }
    m_owner = owner;
    m_connector = connector;
    m_blob = blob;
    m_edid = edid;
    m_recentUntil = now + WINDOW_MS;
    m_deadline = 0;
    m_testUsed = m_commitUsed = false;
    m_committedUntil = 0;
  }

  bool Matches(Owner owner) const { return owner.stream && m_owner == owner; }
  bool IsStale(Owner owner) const { return m_owner.stream && !Matches(owner); }

  void FirstPresented(Owner owner, uint64_t now)
  {
    if (Matches(owner))
    {
      m_committedUntil = now + WINDOW_MS;
      m_lastPresentedGeneration = owner.generation;
      m_handoffUntil = 0;
      m_handoffUsed = false;
    }
  }

  void Stop()
  {
    Finish();
    m_recentUntil = 0;
    m_committedUntil = 0;
  }

  bool PublishedLoss(uint32_t connector, const std::vector<uint8_t>& previousEdid, uint64_t now)
  {
    if (m_deadline || m_handoffUsed || m_handoffUntil || !m_lastPresentedGeneration ||
        connector != m_connector ||
        previousEdid != m_edid)
      return false;

    m_handoffUntil = now + WINDOW_MS;
    return true;
  }

  bool BeginHandoff(Owner owner, uint64_t now)
  {
    if (now >= m_handoffUntil || !owner.stream || !owner.generation ||
        owner.generation == m_lastPresentedGeneration)
      return false;

    m_owner = owner;
    m_deadline = m_handoffUntil;
    m_handoffUntil = 0;
    m_handoffUsed = true;
    m_testUsed = m_commitUsed = false;
    m_cause = Cause::Handoff;
    m_sawAbsence = true;
    return true;
  }

  bool PauseRecovery() const { return Active(Cause::Paused) || Active(Cause::Resuming); }

  // A paused frame can outlive the activation window by hours. Bound the fast
  // polls on loss, then give the HDMI chain one fresh budget on resume.
  bool UpdatePause(Owner owner, bool paused, uint64_t now)
  {
    if (!Matches(owner) || !m_committedUntil || !owner.generation ||
        owner.generation != m_lastPresentedGeneration)
      return false;

    if (paused && (!m_deadline || Active(Cause::Committed)))
    {
      m_cause = Cause::Paused;
      m_sawAbsence = true;
      m_handoffUntil = 0;
    }
    else if (!paused && Active(Cause::Paused))
      m_cause = Cause::Resuming;
    else
      return false;

    m_deadline = now + WAKE_MS;
    return true;
  }

  bool Begin(Cause cause, Owner owner, uint64_t now)
  {
    if (cause != Cause::Committed && cause != Cause::RejectedTest)
      return false;
    auto& used = cause == Cause::Committed ? m_commitUsed : m_testUsed;
    if (!Matches(owner) || m_deadline || used ||
        now >= (cause == Cause::Committed ? m_committedUntil : m_recentUntil))
      return false;

    used = true;
    m_cause = cause;
    if (cause == Cause::Committed)
      m_handoffUntil = 0;
    m_sawAbsence = cause == Cause::Committed;
    m_deadline = now + WINDOW_MS;
    return true;
  }

  bool Active(Cause cause) const { return m_deadline && m_cause == cause; }
  bool Polling(uint64_t now) const { return now < m_deadline; }

  Result Inspect(uint32_t connector, uint64_t blob, const std::vector<uint8_t>& edid,
                 bool supportsTVLed, uint64_t now)
  {
    if (!m_deadline || connector != m_connector ||
        (now >= m_deadline && !Active(Cause::Paused)))
      return Result::Failed;

    if (edid.empty())
    {
      if (blob && !(PauseRecovery() && blob == UINT64_MAX))
        return Result::Failed;
      m_sawAbsence = true;
      return Result::Waiting;
    }

    return supportsTVLed && edid == m_edid && (m_sawAbsence || blob != m_blob)
               ? Result::Ready
               : Result::Failed;
  }

  void Finish() { m_deadline = 0; }

private:
  // The KMS connector can be unavailable for roughly one second after a modeset.
  static constexpr uint64_t WINDOW_MS = 1800;
  static constexpr uint64_t WAKE_MS = 5000;
  Owner m_owner;
  uint64_t m_recentUntil{};
  uint64_t m_deadline{};
  uint64_t m_committedUntil{};
  uint64_t m_handoffUntil{};
  uint64_t m_lastPresentedGeneration{};
  uint64_t m_blob{};
  uint32_t m_connector{};
  std::vector<uint8_t> m_edid;
  Cause m_cause{Cause::RejectedTest};
  bool m_testUsed{};
  bool m_commitUsed{};
  bool m_handoffUsed{};
  bool m_sawAbsence{};
};
} // namespace KODI::WINDOWING::GBM
