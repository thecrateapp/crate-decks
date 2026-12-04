#include "crate/library/deckcratestate.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QMap>
#include <QSet>
#include <memory>
#include <vector>

#include "control/controlobject.h"
#include "control/controlproxy.h"
#include "crate/ui/skin/deckdisplaycontrols.h"
#include "mixer/playerinfo.h"
#include "test/mixxxtest.h"
#include "track/track.h"

namespace {

using crate::DeckDisplayControls;
using crate::analysis::MixProfile;
using crate::cache::TrackKey;
using crate::library::DeckCrateState;
using mixxx::audio::FramePos;

const QString kDeck1 = QStringLiteral("[Channel1]");
constexpr int kSampleRate = 44100;
// The downbeat at 2000 ms, as engine samples
constexpr double kDownbeatSamples = 2.0 * 44100 * 2;

class CrateDeckStateTest : public MixxxTest {
  protected:
    CrateDeckStateTest() {
        // What PlayerInfo reads; no decks of its own to follow
        addControl(QStringLiteral("[Master]"), QStringLiteral("crossfader"), 0.0);
        addControl(QStringLiteral("[App]"), QStringLiteral("num_decks"), 0.0);
        addControl(QStringLiteral("[App]"), QStringLiteral("num_samplers"), 0.0);
        addControl(QStringLiteral("[App]"), QStringLiteral("num_preview_decks"), 0.0);
        PlayerInfo::create();
        m_pControls = std::make_unique<DeckDisplayControls>([](const QString& group) {
            return PlayerInfo::instance().getTrackInfo(group);
        });
        DeckCrateState::Options options;
        options.pPlayerInfo = &PlayerInfo::instance();
        options.trackOfFile = [](const QString& location) -> std::optional<TrackKey> {
            if (!location.contains(QStringLiteral("crate-"))) {
                return std::nullopt;
            }
            return TrackKey{QStringLiteral("srv-1"), location};
        };
        options.isCached = [this](const TrackKey& key) {
            return m_cached.contains(key.entityUid);
        };
        options.profileOf = [this](const TrackKey&, DeckCrateState::ProfileDone done) {
            m_requests.push_back(std::move(done));
        };
        options.pControls = m_pControls.get();
        m_pState = std::make_unique<DeckCrateState>(std::move(options));
    }

    ~CrateDeckStateTest() override {
        m_pState.reset();
        m_pControls.reset();
        PlayerInfo::destroy();
    }

    void addControl(const QString& group, const QString& item, double value) {
        m_appControls.push_back(std::make_unique<ControlObject>(
                ConfigKey(group, item), true, false, false, value));
    }

    static TrackPointer track(const QString& name) {
        TrackPointer pTrack = Track::newTemporary(
                QDir::temp().filePath(name + QStringLiteral(".mp3")));
        pTrack->setAudioProperties(mixxx::audio::ChannelCount::stereo(),
                mixxx::audio::SampleRate(kSampleRate),
                mixxx::audio::Bitrate(),
                mixxx::Duration::fromSeconds(600));
        pTrack->trySetBeats(grid(0.0));
        return pTrack;
    }

    static mixxx::BeatsPointer grid(double offsetMs) {
        return mixxx::Beats::fromConstTempo(mixxx::audio::SampleRate(kSampleRate),
                FramePos(offsetMs * kSampleRate / 1000.0),
                mixxx::Bpm(120.0));
    }

    static void load(const TrackPointer& pTrack) {
        PlayerInfo::instance().setTrackInfo(kDeck1, pTrack);
        QCoreApplication::processEvents();
    }

    /// The server answers the oldest open profile request
    void answerProfile() {
        ASSERT_FALSE(m_requests.empty());
        MixProfile profile;
        profile.downbeatAnchorMs = 2000;
        profile.timeSignature = 4;
        const auto done = m_requests.front();
        m_requests.erase(m_requests.begin());
        done(profile);
    }

    static double downbeat() {
        return ControlObject::get(ConfigKey(kDeck1, QStringLiteral("crate_downbeat_position")));
    }
    static double cached() {
        return ControlObject::get(ConfigKey(kDeck1, QStringLiteral("crate_track_cached")));
    }

    std::vector<std::unique_ptr<ControlObject>> m_appControls;
    QSet<QString> m_cached;
    std::vector<DeckCrateState::ProfileDone> m_requests;
    std::unique_ptr<DeckDisplayControls> m_pControls;
    std::unique_ptr<DeckCrateState> m_pState;
};

TEST_F(CrateDeckStateTest, CrateTrackGetsItsDownbeatAndCached) {
    const TrackPointer pTrack = track(QStringLiteral("crate-a"));
    m_cached.insert(pTrack->getLocation());
    load(pTrack);
    EXPECT_EQ(-1.0, downbeat());
    EXPECT_EQ(1.0, cached());
    answerProfile();
    EXPECT_DOUBLE_EQ(kDownbeatSamples, downbeat());

    load(TrackPointer());
    EXPECT_EQ(-1.0, downbeat());
    EXPECT_EQ(0.0, cached());
}

TEST_F(CrateDeckStateTest, LocalTrackHasNeither) {
    load(track(QStringLiteral("local")));
    EXPECT_TRUE(m_requests.empty());
    EXPECT_EQ(-1.0, downbeat());
    EXPECT_EQ(0.0, cached());
}

TEST_F(CrateDeckStateTest, GridMovedByTheDjDropsTheBars) {
    const TrackPointer pTrack = track(QStringLiteral("crate-a"));
    load(pTrack);
    answerProfile();
    ASSERT_DOUBLE_EQ(kDownbeatSamples, downbeat());
    pTrack->trySetBeats(grid(30.0));
    QCoreApplication::processEvents();
    EXPECT_EQ(-1.0, downbeat());
    // Back on the anchor, the bars come back
    pTrack->trySetBeats(grid(0.0));
    QCoreApplication::processEvents();
    EXPECT_DOUBLE_EQ(kDownbeatSamples, downbeat());
}

// Halved or doubled on a paused deck, the grid keeps its beat on the
// downbeat but counts other bars: whoever counts them has to hear of it
TEST_F(CrateDeckStateTest, AnEditedGridIsAnnounced) {
    const TrackPointer pTrack = track(QStringLiteral("crate-a"));
    load(pTrack);
    answerProfile();
    ASSERT_DOUBLE_EQ(kDownbeatSamples, downbeat());
    ControlProxy proxy(kDeck1, QStringLiteral("crate_downbeat_position"));
    int announced = 0;
    QObject listener;
    proxy.connectValueChanged(&listener, [&announced](double) {
        ++announced;
    });
    pTrack->trySetBeats(mixxx::Beats::fromConstTempo(
            mixxx::audio::SampleRate(kSampleRate), FramePos(0.0), mixxx::Bpm(240.0)));
    QCoreApplication::processEvents();
    EXPECT_GT(announced, 0);
    EXPECT_DOUBLE_EQ(kDownbeatSamples, downbeat());
}

TEST_F(CrateDeckStateTest, LateProfileOfAnotherTrackIsIgnored) {
    load(track(QStringLiteral("crate-a")));
    load(track(QStringLiteral("local")));
    answerProfile();
    EXPECT_EQ(-1.0, downbeat());
}

TEST_F(CrateDeckStateTest, CachedFollowsTheCache) {
    const TrackPointer pTrack = track(QStringLiteral("crate-a"));
    load(pTrack);
    EXPECT_EQ(0.0, cached());
    m_cached.insert(pTrack->getLocation());
    m_pState->cacheChanged();
    EXPECT_EQ(1.0, cached());
}

// At quit CrateServers, and its controls, go before the decks unload their
// tracks
TEST_F(CrateDeckStateTest, OutlivesTheDeckControls) {
    load(track(QStringLiteral("crate-a")));
    m_pControls.reset();
    load(TrackPointer());
    m_pState->cacheChanged();
    answerProfile();
}

} // namespace
