#include "crate/ui/skin/deckdisplaycontrols.h"

#include <gtest/gtest.h>

#include <QMap>

#include "control/controlobject.h"
#include "test/mixxxtest.h"
#include "track/track.h"

namespace {

using crate::DeckDisplayControls;
using crate::LiveMix;

const QStringList kMixItems = {QStringLiteral("crate_mix_start_position"),
        QStringLiteral("crate_mix_entry_position"),
        QStringLiteral("crate_bass_swap_position"),
        QStringLiteral("crate_mix_end_position")};

QString deck(int number) {
    return QStringLiteral("[Channel%1]").arg(number);
}

double value(int number, const QString& item) {
    return ControlObject::get(ConfigKey(deck(number), item));
}

class CrateDeckDisplayControlsTest : public MixxxTest {
  protected:
    CrateDeckDisplayControlsTest()
            : m_controls([this](const QString& group) { return m_tracks.value(group); }) {
    }

    void load(int number) {
        TrackPointer pTrack = Track::newTemporary();
        pTrack->setAudioProperties(mixxx::audio::ChannelCount::stereo(),
                mixxx::audio::SampleRate(44100),
                mixxx::audio::Bitrate(),
                mixxx::Duration::fromSeconds(600));
        m_tracks.insert(deck(number), pTrack);
    }

    static LiveMix::Snapshot snapshot(int outgoing, int incoming) {
        LiveMix::Snapshot snapshot;
        snapshot.outgoingGroup = deck(outgoing);
        snapshot.incomingGroup = deck(incoming);
        snapshot.bassHandoff = true;
        snapshot.startMs = 1000.0;
        snapshot.exitMs = 5000.0;
        snapshot.bassSwapMs = 3000.0;
        snapshot.entryMs = 500.0;
        snapshot.incomingExitMs = 4500.0;
        snapshot.incomingBassSwapMs = 2500.0;
        return snapshot;
    }

    void expectNoMix(int number) {
        for (const QString& item : kMixItems) {
            EXPECT_EQ(-1.0, value(number, item)) << number << " " << item.toStdString();
        }
    }

    QMap<QString, TrackPointer> m_tracks;
    DeckDisplayControls m_controls;
};

TEST_F(CrateDeckDisplayControlsTest, StartsWithoutValues) {
    for (int number = 1; number <= DeckDisplayControls::kDecks; ++number) {
        expectNoMix(number);
        EXPECT_EQ(-1.0, value(number, QStringLiteral("crate_downbeat_position")));
        EXPECT_EQ(0.0, value(number, QStringLiteral("crate_track_cached")));
    }
}

TEST_F(CrateDeckDisplayControlsTest, MarksTheMixInEngineSamples) {
    load(1);
    load(2);
    m_controls.showMix(snapshot(1, 2));
    // Stereo engine samples: 1000 ms at 44.1 kHz
    EXPECT_DOUBLE_EQ(88200.0, value(1, kMixItems[0]));
    EXPECT_EQ(-1.0, value(1, kMixItems[1]));
    EXPECT_DOUBLE_EQ(264600.0, value(1, kMixItems[2]));
    EXPECT_DOUBLE_EQ(441000.0, value(1, kMixItems[3]));
    EXPECT_EQ(-1.0, value(2, kMixItems[0]));
    EXPECT_DOUBLE_EQ(44100.0, value(2, kMixItems[1]));
    EXPECT_DOUBLE_EQ(220500.0, value(2, kMixItems[2]));
    EXPECT_EQ(-1.0, value(2, kMixItems[3]));
}

TEST_F(CrateDeckDisplayControlsTest, ClearsEveryDeckWithoutAMix) {
    load(1);
    load(2);
    m_controls.showMix(snapshot(1, 2));
    m_controls.showMix(std::nullopt);
    expectNoMix(1);
    expectNoMix(2);
}

// From deck 4 to deck 3: nothing of an earlier mix stays on decks 1 and 2
TEST_F(CrateDeckDisplayControlsTest, MarksDecksThreeAndFour) {
    for (int number = 1; number <= 4; ++number) {
        load(number);
    }
    m_controls.showMix(snapshot(1, 2));
    m_controls.showMix(snapshot(4, 3));
    expectNoMix(1);
    expectNoMix(2);
    EXPECT_DOUBLE_EQ(88200.0, value(4, kMixItems[0]));
    EXPECT_DOUBLE_EQ(44100.0, value(3, kMixItems[1]));
}

TEST_F(CrateDeckDisplayControlsTest, NoPositionWithoutATrack) {
    load(2);
    m_controls.showMix(snapshot(1, 2));
    expectNoMix(1);
    EXPECT_DOUBLE_EQ(44100.0, value(2, kMixItems[1]));
}

TEST_F(CrateDeckDisplayControlsTest, DownbeatAndCached) {
    m_controls.setDownbeat(deck(3), 1234.0);
    m_controls.setCached(deck(3), true);
    EXPECT_EQ(1234.0, value(3, QStringLiteral("crate_downbeat_position")));
    EXPECT_EQ(1.0, value(3, QStringLiteral("crate_track_cached")));
    m_controls.setDownbeat(deck(3), std::nullopt);
    m_controls.setCached(deck(3), false);
    EXPECT_EQ(-1.0, value(3, QStringLiteral("crate_downbeat_position")));
    EXPECT_EQ(0.0, value(3, QStringLiteral("crate_track_cached")));
    // A group that is not a deck is ignored
    m_controls.setCached(QStringLiteral("[Sampler1]"), true);
}

} // namespace
