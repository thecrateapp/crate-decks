#include "crate/smartmix/planvalidator.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "test/mixxxtest.h"

namespace {

using crate::PlanValidator;
using crate::TransitionPlan;

// Local refinement (plan ST7): a plan Decks changed is checked against the
// server's policyLimits before the director takes it, on the real v3 menus
// of real-v3-menu-response.json.
class CratePlanValidatorTest : public MixxxTest {
  protected:
    QJsonObject object(const QString& name) const {
        QFile file(getTestDir().filePath(QStringLiteral("crate/data/transition-plans/") + name));
        EXPECT_TRUE(file.open(QIODevice::ReadOnly)) << name.toStdString();
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    /// The plan of the beatmatch edge (0) or of the crossfade edge (1).
    TransitionPlan menuPlan(int position) const {
        const auto result = TransitionPlan::fromJson(
                object(QStringLiteral("real-v3-menu-response.json"))
                        .value(QStringLiteral("plans"))
                        .toArray()
                        .at(position)
                        .toObject());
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

    QStringList violations(const TransitionPlan& plan) const {
        return PlanValidator::violations(plan,
                durationMs(plan.outgoingTrackEntityUid),
                durationMs(plan.incomingTrackEntityUid));
    }
};

TEST_F(CratePlanValidatorTest, AcceptsTheServersMenu) {
    for (const int position : {0, 1}) {
        const TransitionPlan plan = menuPlan(position);
        ASSERT_EQ(8, static_cast<int>(plan.candidates.size()));
        for (const auto& candidate : plan.candidates) {
            EXPECT_EQ(QStringList(), violations(candidate.plan))
                    << "edge " << position << " candidate " << candidate.index;
        }
    }
}

TEST_F(CratePlanValidatorTest, RejectsTempoGainAndDurationOutsideTheLimits) {
    const TransitionPlan beatmatch = menuPlan(0);
    ASSERT_TRUE(beatmatch.policyLimits.has_value());
    ASSERT_DOUBLE_EQ(0.04, beatmatch.policyLimits->maxTempoAdjustment);

    // Tempo: the server's 4 %, not the schema's 6 %
    TransitionPlan faster = beatmatch;
    faster.incomingTempoRatio = 1.05;
    EXPECT_TRUE(violations(faster).contains(QStringLiteral("tempo_out_of_range")));

    // Gain: a cut beyond maximumCutDb that is not the peak-limited gain,
    // and a boost above the peak limit
    TransitionPlan quieter = beatmatch;
    quieter.incomingGainDb = -beatmatch.policyLimits->maxCutDb - 1.0;
    EXPECT_TRUE(violations(quieter).contains(QStringLiteral("gain_out_of_range")));
    TransitionPlan louder = beatmatch;
    louder.outgoingGainDb = beatmatch.policyLimits->outgoingPeakLimitedGainDb + 1.0;
    EXPECT_TRUE(violations(louder).contains(QStringLiteral("true_peak_exceeded")));

    // Duration: longer than the longest blend, shorter than the shortest
    // transition
    TransitionPlan longer = beatmatch;
    longer.durationMs = beatmatch.policyLimits->maxLongBeatmatchMs + 1;
    EXPECT_TRUE(violations(longer).contains(QStringLiteral("duration_out_of_range")));
    TransitionPlan shorter = beatmatch;
    shorter.durationMs = beatmatch.policyLimits->minTransitionMs - 1;
    shorter.beatPhaseOffsetMs = 0;
    EXPECT_TRUE(violations(shorter).contains(QStringLiteral("duration_out_of_range")));

    // Within them, the plan passes
    EXPECT_EQ(QStringList(), violations(beatmatch));
}

TEST_F(CratePlanValidatorTest, NeedsTheServersLimits) {
    TransitionPlan plan = menuPlan(0);
    plan.policyLimits.reset();
    EXPECT_EQ(QStringList{QStringLiteral("no_policy_limits")}, violations(plan));
}

TEST_F(CratePlanValidatorTest, RejectsAPlanThatDoesNotFitTheDecksTracks) {
    const TransitionPlan plan = menuPlan(0);
    // The loaded outgoing track ends before the plan's window does
    const QStringList codes = PlanValidator::violations(plan,
            plan.outgoingCueMs + plan.durationMs - 1,
            durationMs(plan.incomingTrackEntityUid));
    EXPECT_TRUE(codes.contains(QStringLiteral("does_not_fit")));
}

TEST_F(CratePlanValidatorTest, ChecksTheStemActions) {
    // Beatmatch with a bass handoff: every action fits
    TransitionPlan beatmatch = menuPlan(0);
    ASSERT_TRUE(beatmatch.isBeatmatch());
    ASSERT_TRUE(beatmatch.hasBassHandoff());
    beatmatch.stemActions = {true, true, true};
    EXPECT_EQ(QStringList(), violations(beatmatch));

    // The bass handoff on stems is the plan's handoff: the server's limits
    // still decide whether there may be one
    TransitionPlan noHandoff = beatmatch;
    noHandoff.policyLimits->bassHandoffAllowed = false;
    EXPECT_TRUE(violations(noHandoff).contains(QStringLiteral("bass_handoff_not_allowed")));

    // A crossfade has no handoff and no matched drums to enter on
    TransitionPlan crossfade = menuPlan(1);
    ASSERT_FALSE(crossfade.isBeatmatch());
    crossfade.stemActions.bassOnStems = true;
    EXPECT_EQ(QStringList{QStringLiteral("stem_bass_handoff_needs_a_handoff")},
            violations(crossfade));
    crossfade.stemActions = {};
    crossfade.stemActions.drumsOnlyEntry = true;
    EXPECT_EQ(QStringList{QStringLiteral("drums_only_entry_needs_beatmatch")},
            violations(crossfade));
    // Its vocals may still be muted
    crossfade.stemActions = {};
    crossfade.stemActions.muteOutgoingVocals = true;
    EXPECT_EQ(QStringList(), violations(crossfade));

    // Without an overlap there is nothing to do on the stems
    TransitionPlan gapless = menuPlan(1);
    gapless.mode = TransitionPlan::Mode::Gapless;
    gapless.durationMs = 0;
    gapless.stemActions.muteOutgoingVocals = true;
    EXPECT_TRUE(violations(gapless).contains(QStringLiteral("stem_actions_need_a_mix")));
}

} // namespace
