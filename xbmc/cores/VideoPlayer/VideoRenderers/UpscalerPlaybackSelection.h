/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>

namespace KODI::VIDEO::UPSCALER
{
// Changes are scoped to one video. Renderers never acquire the lifecycle lock.
class PlaybackSelection
{
public:
  uint64_t Begin(std::optional<int> folder = std::nullopt)
  {
    std::lock_guard lock(m_mutex);
    m_method.store(INHERIT, std::memory_order_relaxed);
    m_folder.store(folder.value_or(INHERIT), std::memory_order_relaxed);
    m_token = ++m_generation;
    return m_token;
  }
  void End(uint64_t token)
  {
    std::lock_guard lock(m_mutex);
    if (token && token == m_token)
    {
      m_method.store(INHERIT, std::memory_order_relaxed);
      m_folder.store(INHERIT, std::memory_order_relaxed);
      m_token = 0;
    }
  }
  uint64_t Token() const
  {
    std::lock_guard lock(m_mutex);
    return m_token;
  }
  bool Set(uint64_t token, int method)
  {
    std::lock_guard lock(m_mutex);
    if (!token || token != m_token || method < -1)
      return false;
    m_method.store(method, std::memory_order_relaxed);
    return true;
  }
  std::optional<int> FolderMethod() const
  {
    if (m_method.load(std::memory_order_relaxed) != INHERIT)
      return std::nullopt;
    const int folder = m_folder.load(std::memory_order_relaxed);
    return folder == INHERIT ? std::nullopt : std::optional{folder};
  }

  int Resolve(int preference) const
  {
    const int method = m_method.load(std::memory_order_relaxed);
    return method == INHERIT ? preference : method;
  }
private:
  static constexpr int INHERIT = -2;
  mutable std::mutex m_mutex;
  std::atomic<int> m_method{INHERIT};
  std::atomic<int> m_folder{INHERIT};
  uint64_t m_generation{};
  uint64_t m_token{};
};
} // namespace KODI::VIDEO::UPSCALER
