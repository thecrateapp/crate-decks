#include <gtest/gtest.h>

#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <map>
#include <memory>

#include "control/controlobject.h"
#include "crate/smartmix/curves.h"
#include "crate/smartmix/eqmap.h"
#include "crate/smartmix/smartmixdirector.h"
#include "engine/enginexfader.h"
#include "test/mixxxtest.h"

// The stem actions of a Smart Mix transition (STEM-D10, plan ST6.PR2): the
// director mutes the outgoing vocals, starts the incoming deck on its drums
// and hands the bass over on the stems, with the decks' stem volumes, at
// most once per tick, and puts the stems back when the transition is
// cancelled.
//
// TEST_GAP: fake controls and a fake clock, as smartmixdirector_test.cpp;
// how the stems sound in a rendered transition is STEM-G2's.

namespace {

using crate::SmartMixDirector;
using crate::TransitionPlan;
using State = SmartMixDirector::State;

const QString kDeck1 = QStringLiteral("[Channel1]");
const QString kDeck2 = QStringLiteral("[Channel2]");
const QString kMaster = QStringLiteral("[Master]");
const QString kMixerProfile = QStringLiteral("[Mixer Profile]");

const QString kBeatmatchOutgoing = QStringLiteral("637bd7c0-380e-5bc7-b841-dc2234cdfaf7");
const QString kBeatmatchIncoming = QStringLiteral("34137088-fcab-5f93-8866-31f1bf6d0871");

constexpr double kTickMs = SmartMixDirector::kTickMs;

enum Stem {
    kDrums = 1,
    kBass = 2,
    kOther = 3,
    kVocals = 4,
};

QString stemGroup(const QString& deck, int stem) {
    return deck.chopped(1) + QStringLiteral("_Stem") + QString::number(stem) + QChar(']');
}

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

/// Two decks with stems and a mixer made of plain controls, without an
/// engine, as in smartmixdirector_test.cpp.
class CrateSmartMixDirectorStemsTest : public MixxxTest {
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
            addControl(group, QStringLiteral("stem_count"), 4.0);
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
            for (int stem = kDrums; stem <= kVocals; ++stem) {
                addControl(stemGroup(group, stem), QStringLiteral("volume"), 1.0);
                addControl(stemGroup(group, stem), QStringLiteral("mute"), 0.0);
            }
        }
        set(kDeck1, QStringLiteral("orientation"), 0.0);
        set(kDeck2, QStringLiteral("orientation"), 2.0);
        addControl(kMaster, QStringLiteral("crossfader"), -1.0);
        addControl(kMixerProfile, QStringLiteral("xFaderMode"), MIXXX_XFADER_ADDITIVE);
        addControl(kMixerProfile, QStringLiteral("xFaderCurve"), EngineXfader::kTransformDefault);
        addControl(kMixerProfile,
                QStringLiteral("xFaderCalibration"),
                EngineXfader::getPowerCalibration(EngineXfader::kTransformDefault));
        addControl(kMixerProfile, QStringLiteral("xFaderReverse"), 0.0);

        auto pEnvironment = std::make_unique<FakeEnvironment>();
        m_pEnvironment = pEnvironment.get();
        m_pDirector = std::make_unique<SmartMixDirector>(std::move(pEnvironment));
    }

    void addControl(const QString& group, const QString& item, double value) {
        const ConfigKey key(group, item);
        m_controls[key] = std::make_unique<ControlObject>(key, true, false, false, value);
    }
    static void set(const QString& group, const QString& item, double value) {
        ControlObject::set(ConfigKey(group, item), value);
    }
    static double get(const QString& group, const QString& item) {
        return ControlObject::get(ConfigKey(group, item));
    }
    static double volume(const QString& deck, int stem) {
        return get(stemGroup(deck, stem), QStringLiteral("volume"));
    }
    static void setVolume(const QString& deck, int stem, double value) {
        set(stemGroup(deck, stem), QStringLiteral("volume"), value);
    }
    static double lowGain(const QString& deck) {
        return get(crate::eqmap::effectGroup(deck), crate::eqmap::kLowGain);
    }

    /// The real beatmatch plan, with every stem action.
    TransitionPlan stemPlan() const {
        QFile file(getTestDir().filePath(
                QStringLiteral("crate/data/transition-plans/real-beatmatch.json")));
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        const auto result = TransitionPlan::fromJson(file.readAll());
        EXPECT_TRUE(result.ok());
        TransitionPlan plan = result.ok() ? result.value() : TransitionPlan();
        // Its bass handoff, which the server left off for this edge
        plan.bassHandoff = TransitionPlan::BassHandoff::Balanced;
        plan.stemActions.muteOutgoingVocals = true;
        plan.stemActions.drumsOnlyEntry = true;
        plan.stemActions.bassOnStems = true;
        return plan;
    }

    qint64 trackDurationMs(const QString& uid) const {
        QFile file(getTestDir().filePath(
                QStringLiteral("crate/data/transition-plans/real-tracks.json")));
        EXPECT_TRUE(file.open(QIODevice::ReadOnly));
        return QJsonDocument::fromJson(file.readAll())
                .object()
                .value(QStringLiteral("durationMs"))
                .toObject()
                .value(uid)
                .toInteger();
    }

    void load(const QString& group, const QString& uid, double positionMs = 0.0) {
        set(group, QStringLiteral("duration"), static_cast<double>(trackDurationMs(uid)) / 1000.0);
        m_pEnvironment->tracks.insert(group, uid);
        seek(group, positionMs);
    }

    double positionMs(const QString& group) const {
        return m_pEnvironment->positions.value(group) * get(group, QStringLiteral("duration")) *
                1000.0;
    }

    void seek(const QString& group, double positionMs) {
        const double fraction = positionMs / (get(group, QStringLiteral("duration")) * 1000.0);
        m_pEnvironment->positions.insert(group, fraction);
        set(group, QStringLiteral("playposition"), fraction);
        m_lastPlayposition[group] = fraction;
    }

    void advance(double ms) {
        m_pEnvironment->now += ms;
        for (const QString& group : {kDeck1, kDeck2}) {
            if (get(group, QStringLiteral("play")) > 0.5) {
                seek(group, positionMs(group) + ms * get(group, QStringLiteral("rate_ratio")));
            }
        }
        m_writesThisTick.clear();
        m_pDirector->tick();
        for (const QString& group : {kDeck1, kDeck2}) {
            const double written = get(group, QStringLiteral("playposition"));
            if (written != m_lastPlayposition.value(group)) {
                seek(group, written * get(group, QStringLiteral("duration")) * 1000.0);
            }
        }
    }

    void runFor(double ms) {
        while (ms > 1e-9) {
            const double step = std::min(kTickMs, ms);
            advance(step);
            ms -= step;
        }
    }

    void runWhile(State state, double limitMs = 200000.0) {
        for (double elapsed = 0.0; m_pDirector->state() == state && elapsed < limitMs;
                elapsed += kTickMs) {
            advance(kTickMs);
        }
    }

    /// Deck 1 plays 20 s before the plan's cue; deck 2 waits.
    void loadEdge(const TransitionPlan& plan) {
        load(kDeck1, kBeatmatchOutgoing, static_cast<double>(plan.outgoingCueMs) - 20000.0);
        load(kDeck2, kBeatmatchIncoming);
        set(kDeck1, QStringLiteral("play"), 1.0);
    }

    void armAndStart(const TransitionPlan& plan) {
        ASSERT_TRUE(m_pDirector->arm(kDeck1, kDeck2));
        ASSERT_TRUE(m_pDirector->setPlan(plan));
        runWhile(State::Armed);
        runWhile(State::Preparing);
        ASSERT_EQ(m_pDirector->state(), State::Running);
        m_runStartMs = m_pEnvironment->now;
    }

    void runUntilProgress(double progress) {
        runFor(m_runStartMs + progress * m_pDirector->report().durationMs - m_pEnvironment->now);
    }

    std::map<ConfigKey, std::unique_ptr<ControlObject>> m_controls;
    QHash<QString, double> m_lastPlayposition;
    FakeEnvironment* m_pEnvironment = nullptr;
    std::unique_ptr<SmartMixDirector> m_pDirector;
    double m_runStartMs = 0.0;
    QHash<QString, int> m_writesThisTick;
    int m_maxWritesPerTick = 0;
};

} // namespace

TEST_F(CrateSmartMixDirectorStemsTest, RampsStemVolumeWithinTheOverlap) {
    const TransitionPlan plan = stemPlan();
    ASSERT_TRUE(plan.hasBassHandoff());
    loadEdge(plan);
    // How often each stem volume is written in a tick: once at most
    std::vector<QMetaObject::Connection> connections;
    for (const QString& deck : {kDeck1, kDeck2}) {
        for (int stem = kDrums; stem <= kVocals; ++stem) {
            const ConfigKey key(stemGroup(deck, stem), QStringLiteral("volume"));
            ControlObject* pControl = m_controls[key].get();
            connections.push_back(QObject::connect(pControl,
                    &ControlObject::valueChanged,
                    pControl,
                    [this, group = key.group](double) {
                        m_maxWritesPerTick =
                                std::max(m_maxWritesPerTick, ++m_writesThisTick[group]);
                    }));
        }
    }

    ASSERT_TRUE(m_pDirector->arm(kDeck1, kDeck2));
    ASSERT_TRUE(m_pDirector->setPlan(plan));
    runWhile(State::Armed);
    ASSERT_EQ(m_pDirector->state(), State::Preparing);
    // Prepared: the incoming deck will start on its drums alone
    EXPECT_EQ(1.0, volume(kDeck2, kDrums));
    EXPECT_EQ(0.0, volume(kDeck2, kBass));
    EXPECT_EQ(0.0, volume(kDeck2, kOther));
    EXPECT_EQ(0.0, volume(kDeck2, kVocals));
    EXPECT_EQ(1.0, volume(kDeck1, kVocals));
    runWhile(State::Preparing);
    ASSERT_EQ(m_pDirector->state(), State::Running);
    m_runStartMs = m_pEnvironment->now;
    const double handoff = plan.handoffProgress;

    // The outgoing vocals stay until both decks reach full level, where they
    // would collide, and are gone by then (STEM-G2: muted from the start of
    // the overlap, they deepened the loudness dip)
    const double fullLevel = crate::curves::fullLevelStart(false);
    runUntilProgress(fullLevel - crate::curves::kBassSwapFraction - 0.02);
    EXPECT_EQ(1.0, volume(kDeck1, kVocals));
    runUntilProgress(fullLevel - crate::curves::kBassSwapFraction / 2.0);
    EXPECT_GT(volume(kDeck1, kVocals), 0.0);
    EXPECT_LT(volume(kDeck1, kVocals), 1.0);
    runUntilProgress(fullLevel + 0.01);
    EXPECT_EQ(0.0, volume(kDeck1, kVocals));
    EXPECT_EQ(1.0, volume(kDeck1, kDrums));
    EXPECT_EQ(1.0, volume(kDeck1, kOther));

    // Before the handoff: the outgoing bass, the incoming drums alone
    runUntilProgress(handoff - 0.1);
    EXPECT_EQ(1.0, volume(kDeck1, kBass));
    EXPECT_EQ(0.0, volume(kDeck2, kBass));
    EXPECT_EQ(0.0, volume(kDeck2, kVocals));
    EXPECT_EQ(1.0, volume(kDeck2, kDrums));

    // Across the handoff the stems swap, on the stems and not on the EQs
    runUntilProgress(handoff);
    EXPECT_NEAR(0.5, volume(kDeck1, kBass), 0.1);
    EXPECT_NEAR(0.5, volume(kDeck2, kBass), 0.1);
    EXPECT_NEAR(crate::eqmap::kNeutralGain, lowGain(kDeck1), 1e-9);
    EXPECT_NEAR(crate::eqmap::kNeutralGain, lowGain(kDeck2), 1e-9);

    runUntilProgress(handoff + 0.1);
    EXPECT_EQ(0.0, volume(kDeck1, kBass));
    EXPECT_EQ(1.0, volume(kDeck2, kBass));
    EXPECT_EQ(1.0, volume(kDeck2, kOther));
    EXPECT_EQ(1.0, volume(kDeck2, kVocals));

    runWhile(State::Running);
    EXPECT_EQ(m_pDirector->state(), State::Completed);
    // The incoming deck plays on with all its stems
    for (int stem = kDrums; stem <= kVocals; ++stem) {
        EXPECT_EQ(1.0, volume(kDeck2, stem)) << "stem " << stem;
    }
    EXPECT_EQ(1, m_maxWritesPerTick);
    for (const auto& connection : connections) {
        QObject::disconnect(connection);
    }
}

TEST_F(CrateSmartMixDirectorStemsTest, RestoresStemsWhenATransitionIsCancelled) {
    const TransitionPlan plan = stemPlan();
    loadEdge(plan);
    // The DJ's own stem levels
    setVolume(kDeck1, kVocals, 0.9);
    setVolume(kDeck1, kBass, 0.8);
    setVolume(kDeck2, kVocals, 0.7);
    setVolume(kDeck2, kOther, 0.6);
    armAndStart(plan);
    runUntilProgress(0.4);
    ASSERT_EQ(0.0, volume(kDeck1, kVocals));
    ASSERT_EQ(0.0, volume(kDeck2, kOther));

    m_pDirector->cancel();
    runFor(kTickMs);
    EXPECT_EQ(m_pDirector->state(), State::Cancelled);
    EXPECT_DOUBLE_EQ(0.9, volume(kDeck1, kVocals));
    EXPECT_DOUBLE_EQ(0.8, volume(kDeck1, kBass));
    EXPECT_DOUBLE_EQ(0.7, volume(kDeck2, kVocals));
    EXPECT_DOUBLE_EQ(0.6, volume(kDeck2, kOther));
    EXPECT_DOUBLE_EQ(1.0, volume(kDeck2, kDrums));
    EXPECT_DOUBLE_EQ(1.0, volume(kDeck2, kBass));
}

TEST_F(CrateSmartMixDirectorStemsTest, RestoresStemsWhenCancelledBeforeTheStart) {
    const TransitionPlan plan = stemPlan();
    loadEdge(plan);
    setVolume(kDeck2, kVocals, 0.7);
    ASSERT_TRUE(m_pDirector->arm(kDeck1, kDeck2));
    ASSERT_TRUE(m_pDirector->setPlan(plan));
    runWhile(State::Armed);
    ASSERT_EQ(m_pDirector->state(), State::Preparing);
    ASSERT_EQ(0.0, volume(kDeck2, kVocals));

    m_pDirector->cancel();
    runFor(kTickMs);
    EXPECT_DOUBLE_EQ(0.7, volume(kDeck2, kVocals));
    EXPECT_DOUBLE_EQ(1.0, volume(kDeck2, kBass));
    EXPECT_DOUBLE_EQ(1.0, volume(kDeck2, kOther));
}

// A deck that plays no stems (no sidecar yet) gets the plan as the server
// made it: the bass handoff on the EQs, no stem touched.
TEST_F(CrateSmartMixDirectorStemsTest, DecksWithoutStemsPlayThePlanOnTheEqs) {
    const TransitionPlan plan = stemPlan();
    set(kDeck2, QStringLiteral("stem_count"), 0.0);
    loadEdge(plan);
    armAndStart(plan);
    runUntilProgress(plan.handoffProgress - 0.1);
    EXPECT_LT(lowGain(kDeck2), crate::eqmap::kNeutralGain);
    EXPECT_EQ(1.0, volume(kDeck2, kOther));
    // The outgoing deck has stems: its vocals still go
    EXPECT_EQ(0.0, volume(kDeck1, kVocals));
    runWhile(State::Running);
    EXPECT_EQ(m_pDirector->state(), State::Completed);
}

// A stem the DJ moves stays where the DJ left it.
TEST_F(CrateSmartMixDirectorStemsTest, LeavesAStemTheDjMoves) {
    const TransitionPlan plan = stemPlan();
    loadEdge(plan);
    armAndStart(plan);
    runUntilProgress(0.1);
    setVolume(kDeck2, kVocals, 0.5);
    runUntilProgress(plan.handoffProgress + 0.1);
    EXPECT_EQ(0.5, volume(kDeck2, kVocals));
    EXPECT_EQ(1.0, volume(kDeck2, kOther));
}
