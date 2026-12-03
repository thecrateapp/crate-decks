#include "crate/grid/barlines.h"

#include <gtest/gtest.h>

#include "control/controlobject.h"
#include "crate/analysis/mixprofile.h"
#include "test/mixxxtest.h"

namespace {

namespace grid = crate::grid;
using mixxx::audio::FramePos;

constexpr int kSampleRate = 44100;
// 120 BPM at 44.1 kHz
constexpr double kBeatFrames = 22050.0;

mixxx::BeatsPointer beats() {
    return mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(kSampleRate), FramePos(0.0), mixxx::Bpm(120.0));
}

FramePos beat(int index) {
    return FramePos(index * kBeatFrames);
}

crate::analysis::MixProfile profile(std::optional<qint64> downbeatMs,
        std::optional<int> timeSignature = 4) {
    crate::analysis::MixProfile value;
    value.downbeatAnchorMs = downbeatMs;
    value.timeSignature = timeSignature;
    return value;
}

TEST(CrateBarLinesTest, DownbeatOnTheGrid) {
    // 2009 ms: within 10 ms of the fifth beat, at 2000 ms
    const auto position = grid::downbeatSamplePosition(profile(2009), beats());
    ASSERT_TRUE(position.has_value());
    EXPECT_DOUBLE_EQ(beat(4).toEngineSamplePos(), *position);
    EXPECT_TRUE(grid::downbeatSamplePosition(profile(1991, std::nullopt), beats()).has_value());
}

TEST(CrateBarLinesTest, NoneFurtherThanTenMs) {
    EXPECT_FALSE(grid::downbeatSamplePosition(profile(2011), beats()).has_value());
    EXPECT_FALSE(grid::downbeatSamplePosition(profile(1989), beats()).has_value());
}

TEST(CrateBarLinesTest, NoneInThreeFour) {
    EXPECT_FALSE(grid::downbeatSamplePosition(profile(2000, 3), beats()).has_value());
}

TEST(CrateBarLinesTest, NoneWithoutAnchorOrGrid) {
    EXPECT_FALSE(grid::downbeatSamplePosition(profile(std::nullopt), beats()).has_value());
    EXPECT_FALSE(
            grid::downbeatSamplePosition(profile(2000), mixxx::BeatsPointer()).has_value());
}

TEST(CrateBarLinesTest, EveryFourthBeatIsABar) {
    const auto pBeats = beats();
    for (const int index : {1, 5, 9, 405}) {
        EXPECT_TRUE(grid::isBarBeat(*pBeats, beat(index), beat(5))) << index;
    }
    for (const int index : {0, 2, 3, 4, 6, 404}) {
        EXPECT_FALSE(grid::isBarBeat(*pBeats, beat(index), beat(5))) << index;
    }
}

TEST(CrateBarLinesTest, PhrasePositionAtBar49Beat3) {
    // Bar 1 starts on beat 1, the first bar beat of the track: bar 49 beat
    // 3 is 48 bars and two beats later
    const auto position =
            grid::phrasePositionAt(*beats(), beat(5), FramePos(beat(195).value() + 100.0));
    ASSERT_TRUE(position.has_value());
    EXPECT_EQ(49, position->bar);
    EXPECT_EQ(3, position->beat);
    EXPECT_EQ(4, position->phrase);
    EXPECT_EQ(1, position->barInPhrase);
    EXPECT_EQ(2, position->beatInPhrase);
}

TEST(CrateBarLinesTest, EmptyBeforeTheFirstBar) {
    EXPECT_FALSE(grid::phrasePositionAt(*beats(), beat(5), beat(0)).has_value());
    const auto first = grid::phrasePositionAt(*beats(), beat(5), beat(1));
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(1, first->bar);
    EXPECT_EQ(1, first->beat);
}

// A bar stands out at any beat grid opacity: the mockup's 20 and 40 %, and
// still two to one at the default 90 %
TEST(CrateBarLinesTest, BarsAreTwiceTheBeats) {
    EXPECT_DOUBLE_EQ(0.4, grid::barLineAlpha(20));
    EXPECT_DOUBLE_EQ(0.2, grid::beatLineAlpha(20));
    EXPECT_DOUBLE_EQ(1.0, grid::barLineAlpha(90));
    EXPECT_DOUBLE_EQ(0.5, grid::beatLineAlpha(90));
    EXPECT_DOUBLE_EQ(0.0, grid::barLineAlpha(0));
    EXPECT_DOUBLE_EQ(0.0, grid::beatLineAlpha(0));
}

class CrateDeckDownbeatTest : public MixxxTest {
};

// What the beat renderers ask for each deck
TEST_F(CrateDeckDownbeatTest, FromTheDecksControl) {
    const QString group = QStringLiteral("[Channel1]");
    EXPECT_FALSE(grid::deckDownbeat(group).has_value());
    ControlObject control(ConfigKey(group, QStringLiteral("crate_downbeat_position")),
            true,
            false,
            false,
            -1.0);
    EXPECT_FALSE(grid::deckDownbeat(group).has_value());
    control.set(beat(4).toEngineSamplePos());
    ASSERT_TRUE(grid::deckDownbeat(group).has_value());
    EXPECT_DOUBLE_EQ(beat(4).value(), grid::deckDownbeat(group)->value());
}

} // namespace
