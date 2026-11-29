#include "crate/playback/progressiveguard.h"

#include <gtest/gtest.h>

#include <QSignalSpy>
#include <memory>

#include "control/controlobject.h"
#include "control/controlpushbutton.h"
#include "crate/cache/rangemap.h"
#include "test/mixxxtest.h"

namespace {

using crate::cache::RangeMap;
using crate::playback::AudioSpan;
using crate::playback::ProgressiveGuard;
using crate::playback::RateMeter;
using crate::playback::WatchedDownload;

const QString kDeck = QStringLiteral("[Channel1]");
/// A track of 300 s whose audio is 9.9 MB after 100 kB of tags and cover:
/// 33,000 bytes a second.
constexpr qint64 kFileBytes = 10'000'000;
constexpr AudioSpan kAudio{100'000, kFileBytes};
constexpr double kDurationSeconds = 300;
constexpr double kBytesPerSecond = 9'900'000 / kDurationSeconds;

/// The byte of the audio `seconds` into the track.
qint64 byteAt(double seconds) {
    return kAudio.start + static_cast<qint64>(seconds * kBytesPerSecond);
}

/// A deck's controls and the download it reads, as a test sets them.
class ProgressiveGuardTest : public MixxxTest {
  protected:
    ProgressiveGuardTest()
            : m_play(ConfigKey(kDeck, QStringLiteral("play"))),
              m_playInhibit(ConfigKey(kDeck, QStringLiteral("crate_play_inhibit"))),
              m_playHeld(ConfigKey(kDeck, QStringLiteral("crate_play_held")), false),
              m_playPosition(ConfigKey(kDeck, QStringLiteral("playposition"))),
              m_duration(ConfigKey(kDeck, QStringLiteral("duration"))),
              m_pRate(std::make_shared<RateMeter>()) {
        m_play.setButtonMode(mixxx::control::ButtonMode::Toggle);
        // The engine buffer's hook, as EngineBuffer::updateIndicatorsAndModifyPlay()
        // has it (ProgressiveGuardEngineTest runs the real one)
        m_play.connectValueChangeRequest(
                &m_play,
                [this](double value) {
                    if (value > 0.0 && m_play.get() <= 0.0 && m_playInhibit.get() > 0.0) {
                        m_playHeld.set(1.0);
                        return;
                    }
                    m_play.setAndConfirm(value);
                },
                Qt::DirectConnection);
        m_duration.set(kDurationSeconds);
    }

    void SetUp() override {
        ProgressiveGuard::Options options;
        options.group = kDeck;
        options.secondsAhead = [this] {
            return m_secondsAhead;
        };
        options.nowMs = [this] {
            return m_nowMs;
        };
        // The test updates it
        options.intervalMs = 0;
        m_pGuard = std::make_unique<ProgressiveGuard>(options);
        m_pConfirmations = std::make_unique<QSignalSpy>(
                m_pGuard.get(), &ProgressiveGuard::confirmationNeeded);
    }

    void TearDown() override {
        m_pConfirmations.reset();
        m_pGuard.reset();
    }

    /// A new load of the download into the deck.
    void attach() {
        WatchedDownload download;
        download.ranges = [this] {
            return m_ranges;
        };
        download.isComplete = [this] {
            return m_complete;
        };
        download.prioritize = [this](qint64 offset) {
            m_prioritized.append(offset);
        };
        download.byteLength = kFileBytes;
        download.audio = kAudio;
        download.pRate = m_pRate;
        m_pGuard->attach(download);
    }

    /// The download goes at `ratio` times the track's bitrate for 3 s.
    void downloadAt(double ratio) {
        for (int step = 0; step <= 12; ++step) {
            m_pRate->sample(m_nowMs, m_rateBytes);
            m_nowMs += 250;
            m_rateBytes += static_cast<qint64>(ratio * kBytesPerSecond / 4);
        }
        m_pRate->sample(m_nowMs, m_rateBytes);
    }

    /// The head, the tail and the audio up to `seconds` are there.
    void downloadedUpTo(double seconds) {
        m_ranges.add(0, byteAt(seconds));
        m_ranges.add(kFileBytes - 1024 * 1024, kFileBytes);
    }

    void pressPlay() {
        m_play.set(1.0);
    }
    bool playing() const {
        return m_play.get() > 0.0;
    }
    double control(const char* item) const {
        return ControlObject::get(ConfigKey(kDeck, QLatin1String(item)));
    }

    ControlPushButton m_play;
    ControlObject m_playInhibit;
    ControlObject m_playHeld;
    ControlObject m_playPosition;
    ControlObject m_duration;
    std::shared_ptr<RateMeter> m_pRate;
    RangeMap m_ranges;
    bool m_complete = false;
    QList<qint64> m_prioritized;
    qint64 m_nowMs = 1'000'000;
    qint64 m_rateBytes = 0;
    int m_secondsAhead = 10;
    std::unique_ptr<ProgressiveGuard> m_pGuard;
    std::unique_ptr<QSignalSpy> m_pConfirmations;
};

TEST_F(ProgressiveGuardTest, BlocksPlayBelowTenSecondsAhead) {
    downloadedUpTo(6);
    downloadAt(4.0);
    attach();
    m_pGuard->update();

    EXPECT_TRUE(m_pGuard->isBuffering());
    EXPECT_NEAR(6.0, m_pGuard->secondsAhead(), 0.1);
    EXPECT_EQ(1.0, control("crate_buffering"));
    EXPECT_NEAR(6.0, control("crate_buffered_ahead"), 0.1);
    // The engine refuses to turn play on
    EXPECT_EQ(1.0, control("crate_play_inhibit"));
    pressPlay();
    EXPECT_FALSE(playing());
    EXPECT_EQ(1, m_pConfirmations->size());

    // 12 s ahead: it plays without asking
    downloadedUpTo(12);
    m_pGuard->update();
    EXPECT_FALSE(m_pGuard->isBuffering());
    EXPECT_EQ(0.0, control("crate_buffering"));
    EXPECT_EQ(0.0, control("crate_play_inhibit"));
    pressPlay();
    EXPECT_TRUE(playing());
    EXPECT_EQ(1, m_pConfirmations->size());
}

TEST_F(ProgressiveGuardTest, BlocksPlayWhenRateBelowOnePointTwo) {
    downloadedUpTo(30);
    downloadAt(1.0);
    attach();
    m_pGuard->update();

    EXPECT_NEAR(1.0, m_pGuard->rateRatio().value_or(0), 0.05);
    EXPECT_TRUE(m_pGuard->isBuffering());
    pressPlay();
    EXPECT_FALSE(playing());
    EXPECT_EQ(1, m_pConfirmations->size());

    downloadAt(1.3);
    m_pGuard->update();
    EXPECT_NEAR(1.3, m_pGuard->rateRatio().value_or(0), 0.05);
    EXPECT_FALSE(m_pGuard->isBuffering());
    pressPlay();
    EXPECT_TRUE(playing());
}

TEST_F(ProgressiveGuardTest, AsksConfirmationOncePerLoad) {
    downloadedUpTo(3);
    downloadAt(0.5);
    attach();
    m_pGuard->update();
    pressPlay();
    ASSERT_EQ(1, m_pConfirmations->size());
    EXPECT_EQ(kDeck, m_pConfirmations->at(0).at(0).toString());
    EXPECT_FALSE(playing());

    // "Play anyway"
    m_pGuard->confirmPlay();
    EXPECT_TRUE(playing());
    // Stopped and played again: no more questions for this load
    m_play.set(0.0);
    pressPlay();
    EXPECT_TRUE(playing());
    EXPECT_EQ(1, m_pConfirmations->size());
    EXPECT_TRUE(m_pGuard->isBuffering());

    // The next load asks again
    m_play.set(0.0);
    attach();
    m_pGuard->update();
    pressPlay();
    EXPECT_FALSE(playing());
    EXPECT_EQ(2, m_pConfirmations->size());
}

TEST_F(ProgressiveGuardTest, DeclinedConfirmationAsksAgain) {
    downloadedUpTo(3);
    downloadAt(2.0);
    attach();
    m_pGuard->update();
    pressPlay();
    EXPECT_FALSE(playing());
    // "Cancel": nothing happens, and the next press asks again
    pressPlay();
    EXPECT_FALSE(playing());
    EXPECT_EQ(2, m_pConfirmations->size());
}

TEST_F(ProgressiveGuardTest, SeekIntoGapSetsBuffering) {
    downloadedUpTo(40);
    downloadAt(3.0);
    attach();
    m_pGuard->update();
    ASSERT_FALSE(m_pGuard->isBuffering());

    // A hot cue in the middle, which is not there yet
    m_playPosition.set(0.5);
    m_pGuard->update();

    EXPECT_TRUE(m_pGuard->isBuffering());
    EXPECT_EQ(0.0, m_pGuard->secondsAhead());
    EXPECT_EQ(1.0, control("crate_buffering"));
    ASSERT_EQ(1, m_prioritized.size());
    EXPECT_NEAR(static_cast<double>(byteAt(150)), static_cast<double>(m_prioritized[0]), 1000.0);
    // Asked once for that place
    m_pGuard->update();
    EXPECT_EQ(1, m_prioritized.size());
}

TEST_F(ProgressiveGuardTest, ClearsBufferingWhenRangeArrives) {
    downloadedUpTo(40);
    downloadAt(3.0);
    attach();
    m_playPosition.set(0.5);
    m_pGuard->update();
    ASSERT_TRUE(m_pGuard->isBuffering());

    // The part it waited for arrives
    m_ranges.add(byteAt(149), byteAt(165));
    downloadAt(3.0);
    m_pGuard->update();

    EXPECT_FALSE(m_pGuard->isBuffering());
    EXPECT_NEAR(15.0, m_pGuard->secondsAhead(), 0.1);
    EXPECT_EQ(0.0, control("crate_buffering"));
}

TEST_F(ProgressiveGuardTest, CompleteOrToTheEndNeverBuffers) {
    // The end of the track is there, whatever the rate
    m_ranges.add(0, byteAt(290));
    m_ranges.add(byteAt(290), kFileBytes);
    downloadAt(0.0);
    attach();
    m_playPosition.set(290.0 / kDurationSeconds);
    m_pGuard->update();
    EXPECT_FALSE(m_pGuard->isBuffering());

    m_ranges.clear();
    m_complete = true;
    m_pGuard->update();
    EXPECT_FALSE(m_pGuard->isBuffering());
}

TEST_F(ProgressiveGuardTest, FollowsTheSecondsOfThePreferences) {
    m_secondsAhead = 20;
    downloadedUpTo(15);
    downloadAt(3.0);
    attach();
    m_pGuard->update();
    EXPECT_TRUE(m_pGuard->isBuffering());
    m_secondsAhead = 10;
    m_pGuard->update();
    EXPECT_FALSE(m_pGuard->isBuffering());
}

TEST_F(ProgressiveGuardTest, DetachedLetsThePlayGo) {
    downloadedUpTo(3);
    downloadAt(0.5);
    attach();
    m_pGuard->update();
    m_pGuard->detach();
    EXPECT_FALSE(m_pGuard->isBuffering());
    EXPECT_EQ(0.0, control("crate_buffering"));
    EXPECT_EQ(0.0, control("crate_play_inhibit"));
    pressPlay();
    EXPECT_TRUE(playing());
    EXPECT_EQ(0, m_pConfirmations->size());
}

TEST_F(ProgressiveGuardTest, PlayingDeckBelowTheRuleGoesOn) {
    downloadedUpTo(30);
    downloadAt(4.0);
    attach();
    m_pGuard->update();
    pressPlay();
    ASSERT_TRUE(playing());

    // The download falls behind: it buffers, but what plays is not stopped
    downloadAt(0.5);
    m_pGuard->update();
    EXPECT_TRUE(m_pGuard->isBuffering());
    EXPECT_EQ(1.0, control("crate_play_inhibit"));
    EXPECT_TRUE(playing());
    EXPECT_EQ(0, m_pConfirmations->size());
}

TEST_F(ProgressiveGuardTest, HeldPressAfterTheRuleIsMetIsDropped) {
    downloadedUpTo(3);
    downloadAt(4.0);
    attach();
    m_pGuard->update();
    // The engine refused a press, which the guard hears after the download
    // caught up
    downloadedUpTo(30);
    m_pGuard->update();
    m_playHeld.set(1.0);
    EXPECT_EQ(0, m_pConfirmations->size());
    EXPECT_FALSE(playing());
}

TEST_F(ProgressiveGuardTest, DownloadedFractionsOfTheTrack) {
    m_ranges.add(0, byteAt(30));
    m_ranges.add(byteAt(150), byteAt(165));
    m_ranges.add(kFileBytes - 1024 * 1024, kFileBytes);
    attach();
    const QList<std::pair<double, double>> parts = m_pGuard->downloadedFractions();
    ASSERT_EQ(3, parts.size());
    EXPECT_NEAR(0.0, parts[0].first, 1e-6);
    EXPECT_NEAR(0.1, parts[0].second, 1e-3);
    EXPECT_NEAR(0.5, parts[1].first, 1e-3);
    EXPECT_NEAR(0.55, parts[1].second, 1e-3);
    EXPECT_NEAR(1.0, parts[2].second, 1e-6);
}

TEST(RateMeterTest, AveragesOverThreeSecondsAndDecaysWhenStalled) {
    RateMeter meter;
    EXPECT_FALSE(meter.bytesPerSecond(0));
    for (qint64 t = 0; t <= 6000; t += 100) {
        meter.sample(t, t * 1000);
    }
    // 1,000 bytes a millisecond
    EXPECT_NEAR(1'000'000.0, meter.bytesPerSecond(6000).value_or(0), 1.0);
    // Nothing more for 1.5 s: half of the window had nothing
    EXPECT_NEAR(500'000.0, meter.bytesPerSecond(7500).value_or(0), 40'000.0);
    // Nothing for the whole window
    EXPECT_NEAR(0.0, meter.bytesPerSecond(9100).value_or(1), 1.0);
}

} // namespace
