#include "crate/smartmix/livemix.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QSignalSpy>

#include "crate/smartmix/smartmixdirector.h"
#include "crate/ui/widgets/transitionplanviewmodel.h"
#include "test/mixxxtest.h"

namespace {

using crate::LiveMix;
using crate::LiveMixInput;
using crate::SmartMixDirector;
using crate::TransitionPlan;
using crate::widgets::PlanDeck;
using crate::widgets::TransitionPlanViewModel;

constexpr int kSampleRate = 44100;
constexpr double kDurationMs = 480000.0;

/// The assistant's long blend: 96 s, dj-blend, bass handoff
TransitionPlan longBlend() {
    QFile file(MixxxTest::getOrInitTestDir().filePath(
            QStringLiteral("crate/data/transition-plans/synthetic-assist-long-blend.json")));
    EXPECT_TRUE(file.open(QIODevice::ReadOnly));
    const auto parsed = TransitionPlan::fromJson(file.readAll());
    EXPECT_TRUE(parsed.ok());
    return parsed.ok() ? parsed.value() : TransitionPlan();
}

PlanDeck planDeck(const QString& group, const QString& title, double bpm) {
    PlanDeck deck;
    deck.group = group;
    deck.title = title;
    deck.durationMs = kDurationMs;
    deck.bpm = bpm;
    deck.pBeats = mixxx::Beats::fromConstTempo(mixxx::audio::SampleRate(kSampleRate),
            mixxx::audio::FramePos(0.0),
            mixxx::Bpm(bpm));
    return deck;
}

LiveMixInput input() {
    LiveMixInput value;
    value.plan = longBlend();
    value.outgoing = planDeck(QStringLiteral("[Channel1]"), QStringLiteral("Lattice"), 124.0);
    value.incoming = planDeck(
            QStringLiteral("[Channel2]"), QStringLiteral("Northbound Static"), 123.5);
    value.outgoingPositionMs = 1000.0;
    return value;
}

class CrateLiveMixTest : public testing::Test {
  protected:
    CrateLiveMixTest() {
        m_input = input();
        m_mix.setSource([this] { return m_input; });
    }

    double startMs() const {
        return SmartMixDirector::startAtMs(m_input->plan, m_input->outgoing.durationMs);
    }

    void moveTo(double positionMs) {
        m_input->outgoingPositionMs = positionMs;
        m_mix.tick();
    }

    std::optional<LiveMixInput> m_input;
    LiveMix m_mix;
};

TEST_F(CrateLiveMixTest, EmptyWithoutASource) {
    LiveMix mix;
    mix.refresh();
    mix.tick();
    EXPECT_FALSE(mix.snapshot().has_value());
    EXPECT_FALSE(mix.progress().has_value());
}

TEST_F(CrateLiveMixTest, MomentsOfABeatmatchWithBassSwap) {
    const TransitionPlan plan = m_input->plan;
    ASSERT_TRUE(plan.isBeatmatch());
    ASSERT_TRUE(plan.hasBassHandoff());
    TransitionPlanViewModel model;
    model.setPlan(plan, m_input->outgoing, m_input->incoming);
    ASSERT_TRUE(model.bassSwap().has_value());

    ASSERT_TRUE(m_mix.snapshot().has_value());
    const LiveMix::Snapshot snapshot = *m_mix.snapshot();
    EXPECT_EQ(QStringLiteral("[Channel1]"), snapshot.outgoingGroup);
    EXPECT_EQ(QStringLiteral("[Channel2]"), snapshot.incomingGroup);
    EXPECT_EQ(LiveMixInput::Phase::Planned, snapshot.phase);
    EXPECT_EQ(TransitionPlan::Mode::Beatmatch, snapshot.mode);
    EXPECT_TRUE(snapshot.bassHandoff);
    EXPECT_DOUBLE_EQ(startMs(), snapshot.startMs);
    EXPECT_DOUBLE_EQ(startMs() + plan.durationMs, snapshot.exitMs);
    ASSERT_TRUE(snapshot.bassSwapMs.has_value());
    EXPECT_DOUBLE_EQ(model.bassSwap()->atMs, *snapshot.bassSwapMs);
    EXPECT_DOUBLE_EQ(plan.startIncomingCueMs(), snapshot.entryMs);
    EXPECT_NEAR(snapshot.entryMs + plan.durationMs * plan.incomingTempoRatio,
            snapshot.incomingExitMs,
            1.0);
    ASSERT_TRUE(snapshot.incomingBassSwapMs.has_value());
    EXPECT_NEAR(snapshot.entryMs +
                    (*snapshot.bassSwapMs - snapshot.startMs) * plan.incomingTempoRatio,
            *snapshot.incomingBassSwapMs,
            1.0);
    // Without a downbeat no bar is named
    EXPECT_FALSE(snapshot.entryBar.has_value());
    EXPECT_FALSE(snapshot.entryOnIntroCue);
}

// The incoming deck names the same bar the outgoing deck's phrase rule counts
// there: from its downbeat, not from the grid's first marker
TEST_F(CrateLiveMixTest, EntryBarCountsFromTheDownbeat) {
    const double beatMs = 60000.0 / 124.0;
    // The downbeat on the third beat of the grid, the transition on beat 401:
    // 399 beats after it, in bar 100 (the first marker would say 101)
    m_input->outgoingDownbeat = mixxx::audio::FramePos(2 * beatMs * kSampleRate / 1000.0);
    m_input->phase = LiveMixInput::Phase::Running;
    m_input->played = std::make_pair(401 * beatMs, 64000.0);
    m_mix.refresh();
    ASSERT_TRUE(m_mix.snapshot().has_value());
    EXPECT_EQ(std::optional<int>(100), m_mix.snapshot()->entryBar);
}

TEST_F(CrateLiveMixTest, EntryOnTheIntroCueIsSaid) {
    crate::widgets::PlanTrackCue intro;
    intro.type = crate::widgets::PlanTrackCue::Type::Intro;
    intro.startMs = static_cast<double>(m_input->plan.incomingCueMs);
    m_input->incoming.cues.append(intro);
    m_mix.refresh();
    ASSERT_TRUE(m_mix.snapshot().has_value());
    EXPECT_TRUE(m_mix.snapshot()->entryOnIntroCue);
}

TEST_F(CrateLiveMixTest, NoHandoffNoSwap) {
    m_input->plan.bassHandoff = TransitionPlan::BassHandoff::None;
    m_mix.refresh();
    ASSERT_TRUE(m_mix.snapshot().has_value());
    EXPECT_FALSE(m_mix.snapshot()->bassHandoff);
    EXPECT_FALSE(m_mix.snapshot()->bassSwapMs.has_value());
    EXPECT_FALSE(m_mix.snapshot()->incomingBassSwapMs.has_value());
}

TEST_F(CrateLiveMixTest, CountsDownInRealTime) {
    ASSERT_GT(startMs(), 10000.0);
    moveTo(startMs() - 10000.0);
    ASSERT_TRUE(m_mix.progress().has_value());
    EXPECT_FALSE(m_mix.progress()->running);
    EXPECT_DOUBLE_EQ(10000.0, m_mix.progress()->msLeft);
    EXPECT_DOUBLE_EQ((startMs() - 10000.0) / startMs(), m_mix.progress()->fraction);

    m_input->outgoing.rate = 1.25;
    moveTo(startMs() - 10000.0);
    EXPECT_DOUBLE_EQ(8000.0, m_mix.progress()->msLeft);
}

TEST_F(CrateLiveMixTest, RunningFollowsWhatTheDirectorPlays) {
    const double start = startMs() + 120.0;
    const double duration = 64000.0;
    m_input->phase = LiveMixInput::Phase::Running;
    m_input->played = std::make_pair(start, duration);
    m_input->outgoingPositionMs = start + 16000.0;
    m_mix.refresh();
    ASSERT_TRUE(m_mix.snapshot().has_value());
    EXPECT_DOUBLE_EQ(start, m_mix.snapshot()->startMs);
    EXPECT_DOUBLE_EQ(start + duration, m_mix.snapshot()->exitMs);
    ASSERT_TRUE(m_mix.progress().has_value());
    EXPECT_TRUE(m_mix.progress()->running);
    EXPECT_DOUBLE_EQ(48000.0, m_mix.progress()->msLeft);
    EXPECT_DOUBLE_EQ(0.25, m_mix.progress()->fraction);
}

// A loop or a seek past the start while the plan still waits
TEST_F(CrateLiveMixTest, PastTheStartWhileWaiting) {
    moveTo(startMs() + 5000.0);
    ASSERT_TRUE(m_mix.progress().has_value());
    EXPECT_DOUBLE_EQ(0.0, m_mix.progress()->msLeft);
    EXPECT_DOUBLE_EQ(1.0, m_mix.progress()->fraction);
}

TEST_F(CrateLiveMixTest, ClearsOnceWhenTheSourceEmpties) {
    ASSERT_TRUE(m_mix.snapshot().has_value());
    QSignalSpy changed(&m_mix, &LiveMix::changed);
    m_input.reset();
    m_mix.refresh();
    m_mix.refresh();
    EXPECT_EQ(1, changed.count());
    EXPECT_FALSE(m_mix.snapshot().has_value());
    EXPECT_FALSE(m_mix.progress().has_value());
}

TEST_F(CrateLiveMixTest, RebuildsForAnotherTrack) {
    QSignalSpy changed(&m_mix, &LiveMix::changed);
    m_mix.refresh();
    EXPECT_EQ(0, changed.count());
    m_input->incoming = planDeck(QStringLiteral("[Channel2]"), QStringLiteral("Other"), 120.0);
    m_mix.refresh();
    EXPECT_EQ(1, changed.count());
}

} // namespace
