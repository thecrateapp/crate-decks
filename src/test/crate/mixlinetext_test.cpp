#include "crate/smartmix/mixlinetext.h"

#include <gtest/gtest.h>

namespace {

using crate::LiveMix;
using crate::LiveMixInput;
using crate::MixLine;
using crate::mixLineFor;
using crate::TransitionPlan;

const QString kA = QStringLiteral("[Channel1]");
const QString kB = QStringLiteral("[Channel2]");

LiveMix::Snapshot beatmatch() {
    LiveMix::Snapshot snapshot;
    snapshot.outgoingGroup = kA;
    snapshot.incomingGroup = kB;
    snapshot.mode = TransitionPlan::Mode::Beatmatch;
    snapshot.bassHandoff = true;
    snapshot.entryMs = 32400.0;
    snapshot.entryBar = 65;
    return snapshot;
}

LiveMix::Progress progress(bool running, double msLeft, double fraction) {
    return LiveMix::Progress{running, msLeft, fraction};
}

TEST(CrateMixLineTest, OutgoingWaiting) {
    const MixLine line = mixLineFor(kA, beatmatch(), progress(false, 47100.0, 0.72));
    EXPECT_EQ(QStringLiteral("Smart Mix · next → B · beatmatch · bass swap"), line.text);
    EXPECT_EQ(QStringLiteral("0:48"), line.countdown);
    EXPECT_DOUBLE_EQ(0.72, line.fraction);
}

TEST(CrateMixLineTest, IncomingWaitingOnItsIntroCue) {
    LiveMix::Snapshot snapshot = beatmatch();
    snapshot.entryOnIntroCue = true;
    const MixLine line = mixLineFor(kB, snapshot, progress(false, 47100.0, 0.5));
    EXPECT_EQ(QStringLiteral("Smart Mix · incoming from A · enters at intro cue"), line.text);
    EXPECT_EQ(QStringLiteral("bar 65"), line.countdown);
}

TEST(CrateMixLineTest, IncomingAtATime) {
    LiveMix::Snapshot snapshot = beatmatch();
    snapshot.entryBar.reset();
    const MixLine line = mixLineFor(kB, snapshot, progress(false, 65000.0, 0.1));
    EXPECT_EQ(QStringLiteral("Smart Mix · incoming from A · enters at 0:32"), line.text);
    EXPECT_EQ(QStringLiteral("1:05"), line.countdown);
}

TEST(CrateMixLineTest, Running) {
    const MixLine out = mixLineFor(kA, beatmatch(), progress(true, 5000.0, 0.25));
    EXPECT_EQ(QStringLiteral("Smart Mix · next → B · beatmatch · bass swap"), out.text);
    EXPECT_EQ(QStringLiteral("0:05"), out.countdown);
    EXPECT_DOUBLE_EQ(0.25, out.fraction);
    const MixLine in = mixLineFor(kB, beatmatch(), progress(true, 5000.0, 0.25));
    EXPECT_EQ(QStringLiteral("mixing"), in.countdown);
}

TEST(CrateMixLineTest, GaplessWithoutSwap) {
    LiveMix::Snapshot snapshot = beatmatch();
    snapshot.mode = TransitionPlan::Mode::Gapless;
    snapshot.bassHandoff = false;
    snapshot.outgoingGroup = QStringLiteral("[Channel3]");
    snapshot.incomingGroup = QStringLiteral("[Channel4]");
    EXPECT_EQ(QStringLiteral("Smart Mix · next → D · gapless"),
            mixLineFor(QStringLiteral("[Channel3]"), snapshot, progress(false, 1.0, 0)).text);
    snapshot.mode = TransitionPlan::Mode::Adaptive;
    EXPECT_EQ(QStringLiteral("Smart Mix · next → D · crossfade"),
            mixLineFor(QStringLiteral("[Channel3]"), snapshot, progress(false, 1.0, 0)).text);
}

TEST(CrateMixLineTest, EmptyForAnotherDeck) {
    for (const MixLine& line :
            {mixLineFor(QStringLiteral("[Channel3]"), beatmatch(), progress(false, 1000.0, 0.5)),
                    mixLineFor(kA, std::nullopt, std::nullopt)}) {
        EXPECT_TRUE(line.text.isEmpty());
        EXPECT_TRUE(line.countdown.isEmpty());
        EXPECT_EQ(0.0, line.fraction);
    }
}

} // namespace
