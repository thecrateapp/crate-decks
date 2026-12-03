#include <gtest/gtest.h>

#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <map>
#include <memory>

#include "control/controlobject.h"
#include "crate/smartmix/eqmap.h"
#include "crate/smartmix/smartmixdirector.h"
#include "engine/enginexfader.h"
#include "test/mixxxtest.h"

// The D15 timing rule for Decks' local refinement (STEM-D10, plan ST7): a
// refined plan replaces the server's only while the director is Armed,
// before it prepares the incoming deck; never in Preparing or Running.

namespace {

using crate::SmartMixDirector;
using crate::TransitionPlan;
using State = SmartMixDirector::State;

const QString kDeck1 = QStringLiteral("[Channel1]");
const QString kDeck2 = QStringLiteral("[Channel2]");

class FakeEnvironment : public crate::SmartMixEnvironment {
  public:
    double nowMs() const override {
        return now;
    }
    double enginePlayPosition(const QString& group) const override {
        return positions.value(group);
    }
    QString trackKey(const QString& group) const override {
        return tracks.value(group);
    }

    double now = 1000.0;
    QHash<QString, double> positions;
    QHash<QString, QString> tracks;
};

/// Two decks and a mixer of plain controls, played by moving their
/// positions with the clock (as in smartmixdirector_test.cpp).
class CrateSmartMixDirectorRefinementTest : public MixxxTest {
  protected:
    void SetUp() override {
        for (const QString& group : {kDeck1, kDeck2}) {
            for (const QString& item : {QStringLiteral("play"),
                         QStringLiteral("playposition"),
                         QStringLiteral("duration"),
                         QStringLiteral("bpm"),
                         QStringLiteral("beat_distance"),
                         QStringLiteral("quantize"),
                         QStringLiteral("sync_enabled"),
                         QStringLiteral("keylock"),
                         QStringLiteral("orientation")}) {
                addControl(group, item, 0.0);
            }
            addControl(group, QStringLiteral("pregain"), 1.0);
            addControl(group, QStringLiteral("rate_ratio"), 1.0);
            const QString eq = crate::eqmap::effectGroup(group);
            for (const QString& item : {crate::eqmap::kLowGain,
                         crate::eqmap::kMidGain,
                         crate::eqmap::kHighGain}) {
                addControl(eq, item, crate::eqmap::kNeutralGain);
            }
            for (const QString& item : {crate::eqmap::kLowKill,
                         crate::eqmap::kMidKill,
                         crate::eqmap::kHighKill}) {
                addControl(eq, item, 0.0);
            }
        }
        ControlObject::set(ConfigKey(kDeck2, QStringLiteral("orientation")), 2.0);
        const QString mixer = QStringLiteral("[Mixer Profile]");
        addControl(QStringLiteral("[Master]"), QStringLiteral("crossfader"), -1.0);
        addControl(mixer, QStringLiteral("xFaderMode"), MIXXX_XFADER_ADDITIVE);
        addControl(mixer, QStringLiteral("xFaderCurve"), EngineXfader::kTransformDefault);
        addControl(mixer,
                QStringLiteral("xFaderCalibration"),
                EngineXfader::getPowerCalibration(EngineXfader::kTransformDefault));
        addControl(mixer, QStringLiteral("xFaderReverse"), 0.0);

        auto pEnvironment = std::make_unique<FakeEnvironment>();
        m_pEnvironment = pEnvironment.get();
        m_pDirector = std::make_unique<SmartMixDirector>(std::move(pEnvironment));

        // The beatmatch edge of the real v3 menu, which carries the server's
        // limits; its second option mixes one phrase later
        m_server = menuPlan();
        ASSERT_EQ(8, static_cast<int>(m_server.candidates.size()));
        m_refined = m_server.candidates[1].plan;
        m_refined.source = TransitionPlan::Source::DecksLocal;
        ASSERT_GT(m_refined.outgoingCueMs, m_server.outgoingCueMs);
    }

    void addControl(const QString& group, const QString& item, double value) {
        const ConfigKey key(group, item);
        m_controls[key] = std::make_unique<ControlObject>(key, true, false, false, value);
    }

    static double get(const QString& group, const QString& item) {
        return ControlObject::get(ConfigKey(group, item));
    }

    QJsonObject object(const QString& name) const {
        QFile file(getTestDir().filePath(QStringLiteral("crate/data/transition-plans/") + name));
        EXPECT_TRUE(file.open(QIODevice::ReadOnly)) << name.toStdString();
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    TransitionPlan menuPlan() const {
        const auto result = TransitionPlan::fromJson(
                object(QStringLiteral("real-v3-menu-response.json"))
                        .value(QStringLiteral("plans"))
                        .toArray()
                        .at(0)
                        .toObject());
        EXPECT_TRUE(result.ok());
        return result.ok() ? result.value() : TransitionPlan();
    }

    void load(const QString& group, const QString& uid, double positionMs) {
        const qint64 durationMs = object(QStringLiteral("real-v3-menu-tracks.json"))
                                          .value(QStringLiteral("durationMs"))
                                          .toObject()
                                          .value(uid)
                                          .toInteger();
        ControlObject::set(ConfigKey(group, QStringLiteral("duration")),
                static_cast<double>(durationMs) / 1000.0);
        m_pEnvironment->tracks.insert(group, uid);
        seek(group, positionMs);
    }

    /// Deck 1 plays `msBeforeCue` before the server's cue; deck 2 waits.
    void loadEdge(double msBeforeCue) {
        load(kDeck1,
                m_server.outgoingTrackEntityUid,
                static_cast<double>(m_server.outgoingCueMs) - msBeforeCue);
        load(kDeck2, m_server.incomingTrackEntityUid, 0.0);
        ControlObject::set(ConfigKey(kDeck1, QStringLiteral("play")), 1.0);
    }

    double positionMs(const QString& group) const {
        return m_pEnvironment->positions.value(group) * get(group, QStringLiteral("duration")) *
                1000.0;
    }

    void seek(const QString& group, double positionMs) {
        const double fraction = positionMs / (get(group, QStringLiteral("duration")) * 1000.0);
        m_pEnvironment->positions.insert(group, fraction);
        ControlObject::set(ConfigKey(group, QStringLiteral("playposition")), fraction);
        m_lastPlayposition[group] = fraction;
    }

    void advance(double ms) {
        m_pEnvironment->now += ms;
        for (const QString& group : {kDeck1, kDeck2}) {
            if (get(group, QStringLiteral("play")) > 0.5) {
                seek(group, positionMs(group) + ms * get(group, QStringLiteral("rate_ratio")));
            }
        }
        m_pDirector->tick();
        for (const QString& group : {kDeck1, kDeck2}) {
            const double written = get(group, QStringLiteral("playposition"));
            if (written != m_lastPlayposition.value(group)) {
                seek(group, written * get(group, QStringLiteral("duration")) * 1000.0);
            }
        }
    }

    void runWhile(State state, double limitMs = 200000.0) {
        for (double elapsed = 0.0; m_pDirector->state() == state && elapsed < limitMs;
                elapsed += SmartMixDirector::kTickMs) {
            advance(SmartMixDirector::kTickMs);
        }
    }

    std::map<ConfigKey, std::unique_ptr<ControlObject>> m_controls;
    QHash<QString, double> m_lastPlayposition;
    FakeEnvironment* m_pEnvironment = nullptr;
    std::unique_ptr<SmartMixDirector> m_pDirector;
    TransitionPlan m_server;
    TransitionPlan m_refined;
};

TEST_F(CrateSmartMixDirectorRefinementTest, TakesARefinementWhileArmed) {
    loadEdge(60000.0);
    ASSERT_TRUE(m_pDirector->arm(kDeck1, kDeck2));
    // Nothing to refine before the server's plan
    EXPECT_FALSE(m_pDirector->refine(m_refined));
    ASSERT_TRUE(m_pDirector->setPlan(m_server));
    ASSERT_EQ(State::Armed, m_pDirector->state());

    EXPECT_TRUE(m_pDirector->refine(m_refined));
    ASSERT_TRUE(m_pDirector->plan().has_value());
    EXPECT_EQ(TransitionPlan::Source::DecksLocal, m_pDirector->plan()->source);
    EXPECT_EQ(m_refined.outgoingCueMs, m_pDirector->plan()->outgoingCueMs);
    EXPECT_EQ(1, m_pDirector->report().candidateIndex);
    EXPECT_DOUBLE_EQ(static_cast<double>(m_refined.outgoingCueMs),
            m_pDirector->report().plannedStartOutgoingMs);

    // It plays the refined plan: the incoming deck enters at its cue, when
    // the outgoing deck reaches its cue
    runWhile(State::Armed);
    runWhile(State::Preparing);
    ASSERT_EQ(State::Running, m_pDirector->state());
    EXPECT_NEAR(static_cast<double>(m_refined.outgoingCueMs),
            m_pDirector->report().startOutgoingMs,
            SmartMixDirector::kTickMs * 2.0);
}

TEST_F(CrateSmartMixDirectorRefinementTest, NeverSwitchesPlansInPreparingOrRunning) {
    loadEdge(20000.0);
    ASSERT_TRUE(m_pDirector->arm(kDeck1, kDeck2));
    ASSERT_TRUE(m_pDirector->setPlan(m_server));
    runWhile(State::Armed);
    ASSERT_EQ(State::Preparing, m_pDirector->state());
    EXPECT_FALSE(m_pDirector->refine(m_refined));
    EXPECT_EQ(TransitionPlan::Source::Server, m_pDirector->plan()->source);
    EXPECT_EQ(m_server.outgoingCueMs, m_pDirector->plan()->outgoingCueMs);

    runWhile(State::Preparing);
    ASSERT_EQ(State::Running, m_pDirector->state());
    EXPECT_FALSE(m_pDirector->refine(m_refined));
    EXPECT_EQ(m_server.outgoingCueMs, m_pDirector->plan()->outgoingCueMs);
    EXPECT_EQ(0, m_pDirector->report().candidateIndex);
}

TEST_F(CrateSmartMixDirectorRefinementTest, NeverSwitchesAHeldTransition) {
    // The assist mode's Prepare prepares at once: its plan is final
    loadEdge(60000.0);
    SmartMixDirector::Options options;
    options.holdStart = true;
    ASSERT_TRUE(m_pDirector->arm(kDeck1, kDeck2, options));
    ASSERT_TRUE(m_pDirector->setPlan(m_server));
    ASSERT_EQ(State::Preparing, m_pDirector->state());
    EXPECT_FALSE(m_pDirector->refine(m_refined));
    EXPECT_EQ(m_server.outgoingCueMs, m_pDirector->plan()->outgoingCueMs);
}

// STEM-G2 finding 1: a refined plan whose start has passed, or comes sooner
// than the director can start it, would start late: it is refused
TEST_F(CrateSmartMixDirectorRefinementTest, RefusesARefinementWhoseStartHasPassed) {
    loadEdge(60000.0);
    ASSERT_TRUE(m_pDirector->arm(kDeck1, kDeck2));
    ASSERT_TRUE(m_pDirector->setPlan(m_server));
    const double positionMs = static_cast<double>(m_server.outgoingCueMs) - 60000.0;
    TransitionPlan passed = m_refined;
    passed.outgoingCueMs = static_cast<qint64>(positionMs) - 5000;
    EXPECT_FALSE(m_pDirector->refine(passed));
    TransitionPlan tooSoon = m_refined;
    tooSoon.outgoingCueMs = static_cast<qint64>(positionMs) +
            static_cast<qint64>(SmartMixDirector::kMinRefinementLeadMs / 2.0);
    EXPECT_FALSE(m_pDirector->refine(tooSoon));
    EXPECT_EQ(TransitionPlan::Source::Server, m_pDirector->plan()->source);
    // A start the director still reaches, even inside its preparation lead
    TransitionPlan soon = m_refined;
    soon.outgoingCueMs = static_cast<qint64>(positionMs) + 5000;
    EXPECT_TRUE(m_pDirector->refine(soon));
    EXPECT_EQ(State::Preparing, m_pDirector->state());
    runWhile(State::Preparing);
    ASSERT_EQ(State::Running, m_pDirector->state());
    EXPECT_LT(m_pDirector->report().lateMs, SmartMixDirector::kTickMs * 2.0);
}

TEST_F(CrateSmartMixDirectorRefinementTest, RejectsARefinementOutsideTheLimits) {
    loadEdge(60000.0);
    ASSERT_TRUE(m_pDirector->arm(kDeck1, kDeck2));
    ASSERT_TRUE(m_pDirector->setPlan(m_server));
    TransitionPlan faster = m_refined;
    faster.incomingTempoRatio = 1.05;
    EXPECT_FALSE(m_pDirector->refine(faster));
    TransitionPlan unbounded = m_refined;
    unbounded.policyLimits.reset();
    EXPECT_FALSE(m_pDirector->refine(unbounded));
    // A plan of another edge is not a refinement of this one
    TransitionPlan other = m_refined;
    other.incomingTrackEntityUid = m_server.outgoingTrackEntityUid;
    EXPECT_FALSE(m_pDirector->refine(other));
    // The server's plan stays, and the director still plays it
    EXPECT_EQ(State::Armed, m_pDirector->state());
    EXPECT_EQ(TransitionPlan::Source::Server, m_pDirector->plan()->source);
}

} // namespace
