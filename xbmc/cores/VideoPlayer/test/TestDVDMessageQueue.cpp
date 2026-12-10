/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDMessageQueue.h"

#include <chrono>
#include <memory>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace
{
class TestSubtitleSeek : public testing::Test
{
protected:
  void SetUp() override { m_queue.Init(); }
  void TearDown() override { m_queue.End(); }

  CDVDMessageQueue m_queue{"player"};
  const std::shared_ptr<CDVDMsgPlayerSeek> m_refresh =
      std::make_shared<CDVDMsgPlayerSeek>(CDVDMsgPlayerSeek::CMode{});
};

TEST_F(TestSubtitleSeek, KeepsPendingTimeOrChapterSeek)
{
  const std::shared_ptr<CDVDMsg> time =
      std::make_shared<CDVDMsgPlayerSeek>(CDVDMsgPlayerSeek::CMode{});
  const std::shared_ptr<CDVDMsg> chapter = std::make_shared<CDVDMsgPlayerSeekChapter>(3);
  for (const auto& request : {time, chapter})
  {
    ASSERT_EQ(MSGQ_OK, m_queue.Put(request));
    m_queue.PutIfNoPendingSeek(m_refresh);
    std::shared_ptr<CDVDMsg> message;
    ASSERT_EQ(MSGQ_OK, m_queue.Get(message, 0ms));
    EXPECT_EQ(request, message);
    EXPECT_EQ(MSGQ_TIMEOUT, m_queue.Get(message, 0ms));
  }
}

TEST_F(TestSubtitleSeek, KeepsPlaybackSeekQueuedAfterRefresh)
{
  const auto chapter = std::make_shared<CDVDMsgPlayerSeekChapter>(3);
  m_queue.PutIfNoPendingSeek(m_refresh);
  ASSERT_EQ(MSGQ_OK, m_queue.Put(chapter));
  std::shared_ptr<CDVDMsg> message;
  ASSERT_EQ(MSGQ_OK, m_queue.Get(message, 0ms));
  EXPECT_EQ(m_refresh, message);
  EXPECT_EQ(1u, m_queue.GetPacketCount(CDVDMsg::PLAYER_SEEK_CHAPTER));
  ASSERT_EQ(MSGQ_OK, m_queue.Get(message, 0ms));
  EXPECT_EQ(chapter, message);
}

TEST_F(TestSubtitleSeek, RefreshesOnceWithoutPlaybackSeek)
{
  m_queue.PutIfNoPendingSeek(m_refresh);
  m_queue.PutIfNoPendingSeek(m_refresh);
  std::shared_ptr<CDVDMsg> message;
  ASSERT_EQ(MSGQ_OK, m_queue.Get(message, 0ms));
  EXPECT_EQ(m_refresh, message);
  EXPECT_EQ(MSGQ_TIMEOUT, m_queue.Get(message, 0ms));
}
} // namespace
