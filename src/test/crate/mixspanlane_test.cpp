#include "crate/ui/widgets/mixspanlane.h"

#include <gtest/gtest.h>

namespace {

using crate::LiveMix;
using crate::mixSpanOf;

const QString kA = QStringLiteral("[Channel1]");
const QString kB = QStringLiteral("[Channel2]");

LiveMix::Snapshot snapshot() {
    LiveMix::Snapshot value;
    value.outgoingGroup = kA;
    value.incomingGroup = kB;
    value.startMs = 300000.0;
    value.exitMs = 360000.0;
    value.entryMs = 10000.0;
    value.incomingExitMs = 70000.0;
    return value;
}

TEST(CrateMixSpanTest, OutgoingAndIncomingFractions) {
    const auto out = mixSpanOf(kA, snapshot(), 400000.0);
    ASSERT_TRUE(out.has_value());
    EXPECT_DOUBLE_EQ(0.75, out->first);
    EXPECT_DOUBLE_EQ(0.9, out->second);
    const auto in = mixSpanOf(kB, snapshot(), 200000.0);
    ASSERT_TRUE(in.has_value());
    EXPECT_DOUBLE_EQ(0.05, in->first);
    EXPECT_DOUBLE_EQ(0.35, in->second);
}

TEST(CrateMixSpanTest, ClampsToTheTrack) {
    const auto out = mixSpanOf(kA, snapshot(), 330000.0);
    ASSERT_TRUE(out.has_value());
    EXPECT_DOUBLE_EQ(1.0, out->second);
}

TEST(CrateMixSpanTest, NoneWithoutDurationOrMix) {
    EXPECT_FALSE(mixSpanOf(kA, snapshot(), 0.0).has_value());
    EXPECT_FALSE(mixSpanOf(kA, std::nullopt, 400000.0).has_value());
    EXPECT_FALSE(mixSpanOf(QStringLiteral("[Channel3]"), snapshot(), 400000.0).has_value());
    // Past the end altogether
    EXPECT_FALSE(mixSpanOf(kA, snapshot(), 200000.0).has_value());
}

} // namespace
