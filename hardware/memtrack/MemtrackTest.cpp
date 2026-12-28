/*
 * Copyright (C) 2026 Meizu PRO 5 Mainline Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <gtest/gtest.h>

#include "MemtrackParser.h"

namespace aidl::android::hardware::memtrack::m86 {
namespace {

TEST(M86MemtrackParserTest, GlobalSumMultiClientAndMalformedLines) {
    constexpr const char* kSample =
            "1001 4096 8192 12288\n"
            "\n"
            "bad line here\n"
            "1001 2048 1024 3072\n"
            "2002 16384 32768 49152\n"
            "-5 100 100 100\n"
            "3003 -1 200 200\n"
            "4004 512 256\n";

    PanfrostMemTotals totals;
    ASSERT_TRUE(parsePanfrostMeminfo(kSample, /*targetPid=*/0, &totals));
    EXPECT_EQ(totals.privateBytes, 4096 + 2048 + 16384);
    EXPECT_EQ(totals.sharedBytes, 8192 + 1024 + 32768);
    EXPECT_EQ(totals.residentBytes, 12288 + 3072 + 49152);

    ASSERT_TRUE(parsePanfrostMeminfo(kSample, /*targetPid=*/1001, &totals));
    EXPECT_EQ(totals.privateBytes, 6144);
    EXPECT_EQ(totals.sharedBytes, 9216);
    EXPECT_EQ(totals.residentBytes, 15360);

    ASSERT_TRUE(parsePanfrostMeminfo(kSample, /*targetPid=*/2002, &totals));
    EXPECT_EQ(totals.privateBytes, 16384);
    EXPECT_EQ(totals.sharedBytes, 32768);
    EXPECT_EQ(totals.residentBytes, 49152);

    ASSERT_TRUE(parsePanfrostMeminfo(kSample, /*targetPid=*/9999, &totals));
    EXPECT_EQ(totals.privateBytes, 0);
    EXPECT_EQ(totals.sharedBytes, 0);
    EXPECT_EQ(totals.residentBytes, 0);

    EXPECT_FALSE(parsePanfrostMeminfo(kSample, /*targetPid=*/-1, &totals));
    EXPECT_FALSE(parsePanfrostMeminfo(kSample, /*targetPid=*/0, nullptr));
}

TEST(M86MemtrackParserTest, EmptyInputReturnsZeros) {
    PanfrostMemTotals totals{1, 2, 3};
    ASSERT_TRUE(parsePanfrostMeminfo("", 0, &totals));
    EXPECT_EQ(totals.privateBytes, 0);
    EXPECT_EQ(totals.sharedBytes, 0);
    EXPECT_EQ(totals.residentBytes, 0);
}

}  // namespace
}  // namespace aidl::android::hardware::memtrack::m86
