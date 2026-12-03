#include "crate/smartmix/localrefiner.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <algorithm>
#include <utility>

#include "crate/smartmix/planvalidator.h"
#include "crate/stems/stemanalyzer.h"
#include "test/mixxxtest.h"

namespace {

using crate::LocalRefiner;
using crate::StemAnalysis;
using crate::StemEvidence;
using crate::TransitionPlan;
using Span = std::pair<qint64, qint64>;

// A level byte well inside every presence cut, and silence.
constexpr char kLoud = static_cast<char>(200);
constexpr char kSilent = 0;

/// A track's `stem-analysis/1` with each stem loud in its spans (track
/// milliseconds) and silent elsewhere.
StemAnalysis analysis(qint64 durationMs,
        const QList<Span>& drums,
        const QList<Span>& bass,
        const QList<Span>& vocals) {
    StemAnalysis result;
    result.durationMs = durationMs;
    const int windows = static_cast<int>(
            (durationMs + StemAnalysis::kHopMs - 1) / StemAnalysis::kHopMs);
    const auto levels = [windows](const QList<Span>& spans) {
        QByteArray bytes(windows, kSilent);
        for (const auto& [start, end] : spans) {
            for (int window = 0; window < windows; ++window) {
                const qint64 centre = window * StemAnalysis::kHopMs + StemAnalysis::kHopMs / 2;
                if (centre >= start && centre < end) {
                    bytes[window] = kLoud;
                }
            }
        }
        return bytes;
    };
    result.levels = {levels(drums), levels(bass), levels({}), levels(vocals)};
    return result;
}

Span whole(qint64 durationMs) {
    return {0, durationMs};
}

// Local refinement (plan ST7, STEM-D10): the server's v3 menus of
// real-v3-menu-response.json scored again with stem evidence measured on
// the decks' own stems.
class CrateLocalRefinerTest : public MixxxTest {
  protected:
    QJsonObject object(const QString& name) const {
        QFile file(getTestDir().filePath(QStringLiteral("crate/data/transition-plans/") + name));
        EXPECT_TRUE(file.open(QIODevice::ReadOnly)) << name.toStdString();
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    /// The beatmatch edge (0) or the crossfade edge (1), with its menu.
    QJsonObject menuJson(int position) const {
        return object(QStringLiteral("real-v3-menu-response.json"))
                .value(QStringLiteral("plans"))
                .toArray()
                .at(position)
                .toObject();
    }

    static TransitionPlan parse(const QJsonObject& json) {
        const auto result = TransitionPlan::fromJson(json);
        EXPECT_TRUE(result.ok());
        return result.ok() ? result.value() : TransitionPlan();
    }

    qint64 durationMs(const QString& uid) const {
        return object(QStringLiteral("real-v3-menu-tracks.json"))
                .value(QStringLiteral("durationMs"))
                .toObject()
                .value(uid)
                .toInteger();
    }

    LocalRefiner::Input input(const TransitionPlan& plan) const {
        LocalRefiner::Input input;
        input.plan = plan;
        input.outgoingDurationMs = durationMs(plan.outgoingTrackEntityUid);
        input.incomingDurationMs = durationMs(plan.incomingTrackEntityUid);
        return input;
    }

    static StemEvidence evidence(const StemAnalysis& analysis) {
        const auto evidence = StemEvidence::fromAnalysis(analysis);
        EXPECT_TRUE(evidence.has_value());
        return evidence.value_or(StemEvidence());
    }
};

TEST_F(CrateLocalRefinerTest, ScoresAsTheServerWithoutLocalEvidence) {
    // The weights mirror the server's (`CandidateWeights`): with the
    // server's own terms, each candidate scores what the server gave it
    for (const int position : {0, 1}) {
        const TransitionPlan plan = parse(menuJson(position));
        for (const auto& candidate : plan.candidates) {
            EXPECT_NEAR(candidate.score,
                    LocalRefiner::score(candidate.breakdown,
                            std::nullopt,
                            candidate.plan.durationMs,
                            TransitionPlan::StemActions(),
                            0),
                    5e-6)
                    << "edge " << position << " candidate " << candidate.index;
        }
    }
}

TEST_F(CrateLocalRefinerTest, EvidenceFollowsThePresenceCuts) {
    StemAnalysis levels = analysis(20000, {whole(20000)}, {}, {{5000, 10000}});
    // The server's cuts (STEM_PRESENCE_CUTS): vocals 18 dB (76 bytes) below
    // the track's loudest still count, one byte more does not
    for (int window = 48; window < 56; ++window) {
        levels.levels[3][window] = static_cast<char>(200 - 76);
    }
    for (int window = 64; window < 72; ++window) {
        levels.levels[3][window] = static_cast<char>(200 - 77);
    }
    const StemEvidence stems = evidence(levels);
    EXPECT_TRUE(stems.present(StemEvidence::Stem::Drums, 100.0));
    EXPECT_FALSE(stems.present(StemEvidence::Stem::Bass, 100.0));
    EXPECT_FALSE(stems.present(StemEvidence::Stem::Vocals, 2000.0));
    EXPECT_TRUE(stems.present(StemEvidence::Stem::Vocals, 7500.0));
    EXPECT_TRUE(stems.present(StemEvidence::Stem::Vocals, 13000.0));
    EXPECT_FALSE(stems.present(StemEvidence::Stem::Vocals, 17000.0));
    // A level is the mean over about a second, so a breath does not split
    // a vocal phrase
    StemAnalysis breath = analysis(20000, {whole(20000)}, {}, {{5000, 10000}});
    breath.levels[3][30] = kSilent;
    EXPECT_TRUE(evidence(breath).present(StemEvidence::Stem::Vocals, 7600.0));
    // Nothing outside the track
    EXPECT_FALSE(stems.present(StemEvidence::Stem::Drums, -1.0));
    EXPECT_FALSE(stems.present(StemEvidence::Stem::Drums, 20001.0));

    StemAnalysis leakage = analysis(20000, {whole(20000)}, {}, {});
    leakage.levels[3].fill(static_cast<char>(63));
    EXPECT_FALSE(evidence(leakage).present(StemEvidence::Stem::Vocals, 7500.0));

    EXPECT_FALSE(StemEvidence::fromAnalysis(StemAnalysis()).has_value());
}

TEST_F(CrateLocalRefinerTest, MeasuresVocalAndBassOverlapOnTheStems) {
    const TransitionPlan crossfade = parse(menuJson(1));
    const LocalRefiner::Input edge = input(crossfade);
    const StemEvidence outgoing = evidence(analysis(edge.outgoingDurationMs,
            {whole(edge.outgoingDurationMs)},
            {whole(edge.outgoingDurationMs)},
            {whole(edge.outgoingDurationMs)}));
    const StemEvidence incoming = evidence(analysis(edge.incomingDurationMs,
            {whole(edge.incomingDurationMs)},
            {whole(edge.incomingDurationMs)},
            {whole(edge.incomingDurationMs)}));
    // Both decks are at full level (a gain of at least 0.5) in the middle
    // third of an equal-power crossfade: 10 s give 3.33 s of voice on voice
    // and of bass on bass
    const LocalRefiner::Measure measure =
            LocalRefiner::measure(crossfade, outgoing, incoming);
    EXPECT_NEAR(3333.0, static_cast<double>(measure.vocalOverlapMs), 60.0);
    EXPECT_NEAR(3333.0, static_cast<double>(measure.bassOverlapMs), 60.0);
    EXPECT_DOUBLE_EQ(0.0, measure.drumsOnlyEntry);
    EXPECT_DOUBLE_EQ(0.0, measure.vocalFreeExit);

    // Muting the outgoing vocals leaves no voice on voice
    TransitionPlan muted = crossfade;
    muted.stemActions.muteOutgoingVocals = true;
    EXPECT_EQ(0, LocalRefiner::measure(muted, outgoing, incoming).vocalOverlapMs);
}

TEST_F(CrateLocalRefinerTest, PrefersACandidateWhoseStemVocalsDoNotCollide) {
    // The server's pick of the crossfade edge mixes from 3:05.974 of the
    // outgoing track; its second option from 2:50.490. The outgoing vocals
    // come in at 3:00, the incoming ones sing from the start.
    const TransitionPlan crossfade = parse(menuJson(1));
    ASSERT_EQ(185974, crossfade.outgoingCueMs);
    ASSERT_EQ(170490, crossfade.candidates[1].plan.outgoingCueMs);
    LocalRefiner::Input edge = input(crossfade);
    edge.outgoing = evidence(analysis(edge.outgoingDurationMs,
            {whole(edge.outgoingDurationMs)},
            {},
            {{180000, edge.outgoingDurationMs}}));
    edge.incoming = evidence(analysis(edge.incomingDurationMs,
            {whole(edge.incomingDurationMs)},
            {},
            {whole(edge.incomingDurationMs)}));

    const auto result = LocalRefiner::refine(edge);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->refined);
    EXPECT_EQ(TransitionPlan::Source::DecksLocal, result->plan.source);
    EXPECT_EQ(1, result->plan.candidateIndex);
    EXPECT_EQ(170490, result->plan.outgoingCueMs);
    EXPECT_FALSE(result->plan.stemActions.any());
    EXPECT_EQ(0, result->measure.vocalOverlapMs);
    EXPECT_GT(result->score, result->serverScore);
    EXPECT_TRUE(result->changes.contains(QStringLiteral("option 2")));
    // It is still within the server's limits
    EXPECT_TRUE(crate::PlanValidator::accepts(
            result->plan, edge.outgoingDurationMs, edge.incomingDurationMs));
}

TEST_F(CrateLocalRefinerTest, KeepsTheServerPlanWhenNoCandidateScoresBetter) {
    // Instrumentals with drums only: nothing collides, and the server's
    // order stands
    const TransitionPlan crossfade = parse(menuJson(1));
    LocalRefiner::Input edge = input(crossfade);
    edge.outgoing = evidence(
            analysis(edge.outgoingDurationMs, {whole(edge.outgoingDurationMs)}, {}, {}));
    edge.incoming = evidence(
            analysis(edge.incomingDurationMs, {whole(edge.incomingDurationMs)}, {}, {}));
    edge.stemActions = true;

    const auto result = LocalRefiner::refine(edge);
    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->refined);
    EXPECT_EQ(TransitionPlan::Source::Server, result->plan.source);
    EXPECT_EQ(0, result->plan.candidateIndex);
    EXPECT_EQ(crossfade.outgoingCueMs, result->plan.outgoingCueMs);
    EXPECT_FALSE(result->plan.stemActions.any());
    EXPECT_DOUBLE_EQ(result->serverScore, result->score);
    EXPECT_TRUE(result->changes.isEmpty());
}

TEST_F(CrateLocalRefinerTest, MutesTheOutgoingVocalsWhenEveryCandidateCollides) {
    // Vocals over both whole tracks: no option of the menu avoids them, a
    // stem action does
    const TransitionPlan beatmatch = parse(menuJson(0));
    LocalRefiner::Input edge = input(beatmatch);
    for (auto* pEvidence : {&edge.outgoing, &edge.incoming}) {
        const qint64 duration = pEvidence == &edge.outgoing ? edge.outgoingDurationMs
                                                            : edge.incomingDurationMs;
        *pEvidence = evidence(analysis(duration, {whole(duration)}, {}, {whole(duration)}));
    }

    // Without stems on the decks there is no action to take
    edge.stemActions = false;
    const auto withoutStems = LocalRefiner::refine(edge);
    ASSERT_TRUE(withoutStems.has_value());
    EXPECT_FALSE(withoutStems->plan.stemActions.any());

    edge.stemActions = true;
    const auto result = LocalRefiner::refine(edge);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->refined);
    EXPECT_EQ(0, result->plan.candidateIndex);
    EXPECT_TRUE(result->plan.stemActions.muteOutgoingVocals);
    EXPECT_EQ(0, result->measure.vocalOverlapMs);
    EXPECT_TRUE(result->changes.contains(QStringLiteral("mute outgoing vocals")));
}

TEST_F(CrateLocalRefinerTest, StepsACandidatesLengthAlongThePhraseLengths) {
    // Without the menu's own 8-bar entry of the pick's phrases (4), the
    // pick is shortened to 8 bars: the outgoing vocals come in 16 s into its
    // 16 bars, and the incoming ones sing from the start
    QJsonObject json = menuJson(0);
    QJsonArray candidates = json.value(QStringLiteral("candidates")).toArray();
    candidates.removeAt(4);
    json.insert(QStringLiteral("candidates"), candidates);
    const TransitionPlan beatmatch = parse(json);
    ASSERT_EQ(16, beatmatch.candidates[0].lengthBars.value_or(0));
    ASSERT_EQ((QList<int>{8, 16, 32}), beatmatch.policyLimits->phraseLengths);
    LocalRefiner::Input edge = input(beatmatch);
    edge.outgoing = evidence(analysis(edge.outgoingDurationMs,
            {whole(edge.outgoingDurationMs)},
            {},
            {{beatmatch.outgoingCueMs + 16000, edge.outgoingDurationMs}}));
    edge.incoming = evidence(analysis(edge.incomingDurationMs,
            {whole(edge.incomingDurationMs)},
            {},
            {whole(edge.incomingDurationMs)}));

    const auto result = LocalRefiner::refine(edge);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->refined);
    EXPECT_EQ(0, result->plan.candidateIndex);
    EXPECT_EQ(beatmatch.outgoingCueMs, result->plan.outgoingCueMs);
    EXPECT_EQ(15610, result->plan.durationMs);
    EXPECT_EQ(0, result->measure.vocalOverlapMs);
    EXPECT_TRUE(result->changes.contains(QStringLiteral("8 bars")));
}

// STEM-G2 finding 1: an option that starts before the outgoing deck can
// still reach it would start late; the refiner leaves it out
TEST_F(CrateLocalRefinerTest, LeavesOutOptionsThatStartTooEarly) {
    const TransitionPlan crossfade = parse(menuJson(1));
    LocalRefiner::Input edge = input(crossfade);
    edge.outgoing = evidence(analysis(edge.outgoingDurationMs,
            {whole(edge.outgoingDurationMs)},
            {},
            {{180000, edge.outgoingDurationMs}}));
    edge.incoming = evidence(analysis(edge.incomingDurationMs,
            {whole(edge.incomingDurationMs)},
            {},
            {whole(edge.incomingDurationMs)}));
    // Its best option mixes from 2:50.490; the deck is past it
    edge.earliestStartMs = 175000;
    const auto result = LocalRefiner::refine(edge);
    ASSERT_TRUE(result.has_value());
    EXPECT_GE(result->plan.outgoingCueMs, 175000);
    EXPECT_NE(170490, result->plan.outgoingCueMs);
    // The server's own plan is kept as the baseline whatever its start
    edge.earliestStartMs = 190000;
    const auto late = LocalRefiner::refine(edge);
    ASSERT_TRUE(late.has_value());
    EXPECT_FALSE(late->refined);
    EXPECT_EQ(crossfade.outgoingCueMs, late->plan.outgoingCueMs);
}

TEST_F(CrateLocalRefinerTest, NeedsTheMenuAndEvidenceOfBothTracks) {
    const TransitionPlan crossfade = parse(menuJson(1));
    LocalRefiner::Input edge = input(crossfade);
    // No evidence
    EXPECT_FALSE(LocalRefiner::refine(edge).has_value());
    edge.outgoing = evidence(
            analysis(edge.outgoingDurationMs, {whole(edge.outgoingDurationMs)}, {}, {}));
    EXPECT_FALSE(LocalRefiner::refine(edge).has_value());
    edge.incoming = evidence(
            analysis(edge.incomingDurationMs, {whole(edge.incomingDurationMs)}, {}, {}));
    EXPECT_TRUE(LocalRefiner::refine(edge).has_value());
    // No menu (planner v2, or a server without `localRefinement`)
    edge.plan.candidates.clear();
    EXPECT_FALSE(LocalRefiner::refine(edge).has_value());
    // No limits to check a change against
    edge.plan = crossfade;
    edge.plan.policyLimits.reset();
    for (auto& candidate : edge.plan.candidates) {
        candidate.plan.policyLimits.reset();
    }
    EXPECT_FALSE(LocalRefiner::refine(edge).has_value());
}

} // namespace
