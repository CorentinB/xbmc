/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/DVDCodecs/Video/HDR10AIMemory.h"

#include <gtest/gtest.h>

using DVBRIDGE::HDR10AIMemory;

namespace
{
constexpr uint64_t MiB = 1024 * 1024;
constexpr uint64_t UHD = 3840ULL * 2176 * 3;
}

TEST(TestHDR10AIMemory, PreservesNativePoolAndFullLookahead)
{
  EXPECT_TRUE(HDR10AIMemory::Admit(22, 22, UHD, 300 * MiB));
  EXPECT_TRUE(HDR10AIMemory::Admit(22, 43, UHD, 2000 * MiB));
  EXPECT_FALSE(HDR10AIMemory::Admit(22, 79, UHD, 2000 * MiB));
  EXPECT_TRUE(HDR10AIMemory::Admit(22, 79, UHD, 3000 * MiB));
  EXPECT_TRUE(HDR10AIMemory::Admit(22, 79, 1920ULL * 1088 * 3, 1000 * MiB));
}

TEST(TestHDR10AIMemory, RejectsUnknownOrImpossibleAllocation)
{
  EXPECT_FALSE(HDR10AIMemory::Admit(22, 79, 0, 4000 * MiB));
  EXPECT_FALSE(HDR10AIMemory::Admit(22, 79, UHD, 0));
  EXPECT_FALSE(HDR10AIMemory::Admit(22, 79, UINT64_MAX, UINT64_MAX));
}
