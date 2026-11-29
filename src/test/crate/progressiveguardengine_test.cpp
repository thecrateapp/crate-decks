// The engine hook that ProgressiveGuard holds play with (F4b follow-up):
// while [ChannelN],crate_play_inhibit is set, play never turns on, whichever
// path presses it, and each press refused that way pulses
// [ChannelN],crate_play_held. The real engine renders each callback on the
// test's thread, as the signal path tests do.

#include <gtest/gtest.h>

#include <QList>
#include <QSignalSpy>
#include <algorithm>
#include <functional>
#include <memory>
#include <span>

#include "control/controlobject.h"
#include "control/controlproxy.h"
#include "controllers/midi/midimessage.h"
#include "crate/cache/rangemap.h"
#include "crate/playback/progressiveguard.h"
#include "test/signalpathtest.h"

namespace {

using crate::cache::RangeMap;
using crate::playback::AudioSpan;
using crate::playback::ProgressiveGuard;
using crate::playback::WatchedDownload;

/// A way to press play: what a press and its release set.
struct PlayPath {
    const char* name;
    std::function<void()> press;
    std::function<void()> release;
};

class ProgressiveGuardEngineTest : public SignalPathTest {
  protected:
    void SetUp() override {
        SignalPathTest::SetUp();
        m_pPlay = std::make_unique<ControlProxy>(m_sGroup1, QStringLiteral("play"));
        // Every value play takes, as the engine could read it
        m_pPlay->connectValueChanged(
                m_pPlay.get(),
                [this](double value) { m_playValues.append(value); },
                Qt::DirectConnection);
        m_pHeld = std::make_unique<ControlProxy>(ConfigKey(m_sGroup1, "crate_play_held"),
                nullptr,
                ControlFlag::NoAssertIfMissing);
        m_pHeld->connectValueChanged(
                m_pHeld.get(), [this](double) { ++m_held; }, Qt::DirectConnection);
        ProcessBuffer();
    }

    void TearDown() override {
        m_pHeld.reset();
        m_pPlay.reset();
        SignalPathTest::TearDown();
    }

    void set(const char* item, double value) {
        ControlObject::set(ConfigKey(m_sGroup1, QLatin1String(item)), value);
    }
    double get(const char* item) const {
        return ControlObject::get(ConfigKey(m_sGroup1, QLatin1String(item)));
    }
    bool playTurnedOn() const {
        return m_playValues.contains(1.0);
    }
    bool rendersSilence() const {
        const std::span<const CSAMPLE> buffer = m_pEngineMixer->getMainBuffer();
        return std::all_of(buffer.begin(), buffer.end(), [](CSAMPLE sample) {
            return sample == 0.0f;
        });
    }

    /// `callbacks` engine callbacks that leave the deck paused and silent.
    void expectHeld(const char* path, int callbacks = 3) {
        for (int callback = 0; callback < callbacks; ++callback) {
            ProcessBuffer();
            EXPECT_EQ(0.0, get("play")) << path << ", callback " << callback;
            EXPECT_TRUE(rendersSilence()) << path << ", callback " << callback;
        }
        EXPECT_FALSE(playTurnedOn()) << path;
    }

    /// The paths that start a paused deck: buttons, controllers, the
    /// keyboard, scripts and Auto DJ, cue-play and previews.
    QList<PlayPath> playPaths() {
        return {
                {"play", [this] { set("play", 1.0); }, [] {}},
                // A controller's or the keyboard's toggle of play
                {"play from MIDI",
                        [] {
                            ControlObject::getControl(ConfigKey(m_sGroup1, "play"))
                                    ->setValueFromMidi(MidiOpCode::NoteOn, 127);
                        },
                        [] {
                            ControlObject::getControl(ConfigKey(m_sGroup1, "play"))
                                    ->setValueFromMidi(MidiOpCode::NoteOff, 0);
                        }},
                // Auto DJ and controller scripts set it through a proxy
                {"play through a proxy", [this] { m_pPlay->set(1.0); }, [] {}},
                {"start_play",
                        [this] { set("start_play", 1.0); },
                        [this] { set("start_play", 0.0); }},
                {"cue_gotoandplay",
                        [this] { set("cue_gotoandplay", 1.0); },
                        [this] { set("cue_gotoandplay", 0.0); }},
                {"cue_play",
                        [this] { set("cue_play", 1.0); },
                        [this] { set("cue_play", 0.0); }},
                // Held at the cue point, the cue button previews
                {"cue_default preview",
                        [this] { set("cue_default", 1.0); },
                        [this] { set("cue_default", 0.0); }},
                {"cue_preview",
                        [this] { set("cue_preview", 1.0); },
                        [this] { set("cue_preview", 0.0); }},
                // Held during a pause, a hot cue previews
                {"hotcue_1_activate preview",
                        [this] { set("hotcue_1_activate", 1.0); },
                        [this] { set("hotcue_1_activate", 0.0); }},
        };
    }

    std::unique_ptr<ControlProxy> m_pPlay;
    std::unique_ptr<ControlProxy> m_pHeld;
    QList<double> m_playValues;
    int m_held = 0;
};

TEST_F(ProgressiveGuardEngineTest, InhibitHoldsEveryPlayPath) {
    // A main cue and a hot cue at the start, where the deck is
    set("cue_set", 1.0);
    set("cue_set", 0.0);
    set("hotcue_1_set", 1.0);
    set("hotcue_1_set", 0.0);
    ProcessBuffer();
    set("crate_play_inhibit", 1.0);

    const QList<PlayPath> paths = playPaths();
    for (const PlayPath& path : paths) {
        const int held = m_held;
        m_playValues.clear();
        path.press();
        EXPECT_EQ(0.0, get("play")) << path.name;
        EXPECT_EQ(0.0, get("play_latched")) << path.name;
        expectHeld(path.name);
        path.release();
        expectHeld(path.name, 1);
        EXPECT_EQ(held + 1, m_held) << path.name << ": the press is told once";
    }
    EXPECT_EQ(0.0, get("playposition"));
}

TEST_F(ProgressiveGuardEngineTest, PlaysOnTheNextCallbackOnceCleared) {
    set("crate_play_inhibit", 1.0);
    set("play", 1.0);
    expectHeld("play");
    EXPECT_EQ(1, m_held);

    set("crate_play_inhibit", 0.0);
    set("play", 1.0);
    EXPECT_EQ(1.0, get("play"));
    ProcessBuffer();
    EXPECT_FALSE(rendersSilence());
    EXPECT_LT(0.0, get("playposition"));
    EXPECT_EQ(1, m_held);
}

TEST_F(ProgressiveGuardEngineTest, PlayingDeckKeepsPlaying) {
    // The inhibit only stops play turning on: a deck that plays when it is
    // set (the download falls behind) goes on, also after a seek
    set("play", 1.0);
    ProcessBuffer();
    set("crate_play_inhibit", 1.0);
    set("playposition", 0.5);
    ProcessBuffer();
    ProcessBuffer();
    EXPECT_EQ(1.0, get("play"));
    EXPECT_FALSE(m_playValues.contains(0.0));
    EXPECT_LT(0.5, get("playposition"));
    EXPECT_EQ(0, m_held);

    // A pause is not held either
    set("play", 0.0);
    EXPECT_EQ(0.0, get("play"));
    EXPECT_EQ(0, m_held);
}

TEST_F(ProgressiveGuardEngineTest, LoadAndPlayIsForTheNewTrack) {
    // The inhibit holds the loaded track: the play of a load is for the
    // track that loads, as the engine buffer already lets it through while
    // nothing is loaded
    set("crate_play_inhibit", 1.0);
    TrackPointer pTrack(Track::newTemporary(getTestDir().filePath(QStringLiteral("sine-30.wav"))));
    m_pMixerDeck1->slotEjectTrack(1.0);
    m_pMixerDeck1->slotLoadTrack(pTrack,
#ifdef __STEM__
            mixxx::StemChannelSelection(),
#endif
            true);
    EngineBuffer* pEngineBuffer = m_pChannel1->getEngineBuffer();
    ProcessBuffer();
    for (int i = 0; i < 2000 && !pEngineBuffer->isTrackLoaded(); ++i) {
        QTest::qSleep(1);
    }
    ASSERT_TRUE(pEngineBuffer->isTrackLoaded());
    ProcessBuffer();
    EXPECT_EQ(1.0, get("play"));
    EXPECT_EQ(0, m_held);
}

TEST_F(ProgressiveGuardEngineTest, DefaultHasNoEffect) {
    EXPECT_EQ(0.0, get("crate_play_inhibit"));
    set("play", 1.0);
    ProcessBuffer();
    EXPECT_EQ(1.0, get("play"));
    EXPECT_FALSE(rendersSilence());
    EXPECT_EQ(0, m_held);
}

/// ProgressiveGuard over the real engine: below the rule a press never
/// sounds and asks for confirmation; confirmPlay() plays.
TEST_F(ProgressiveGuardEngineTest, GuardHoldsPlayBeforeTheEngineReadsIt) {
    ProgressiveGuard::Options options;
    options.group = m_sGroup1;
    options.intervalMs = 0;
    ProgressiveGuard guard(options);
    QSignalSpy confirmations(&guard, &ProgressiveGuard::confirmationNeeded);

    // Two seconds of the track's audio are there, of the ten it needs
    constexpr qint64 kFileBytes = 1'000'000;
    constexpr AudioSpan kAudio{1'000, kFileBytes};
    // As the player sets it once the track's metadata is read
    const double seconds = get("track_samples") / 2.0 / get("track_samplerate");
    ASSERT_LT(10.0, seconds);
    set("duration", seconds);
    RangeMap ranges;
    ranges.add(0, kAudio.start + static_cast<qint64>(kAudio.length() * 2.0 / seconds));
    WatchedDownload download;
    download.ranges = [ranges] { return ranges; };
    download.isComplete = [] { return false; };
    download.byteLength = kFileBytes;
    download.audio = kAudio;
    guard.attach(download);
    ASSERT_TRUE(guard.isBuffering());
    EXPECT_EQ(1.0, get("crate_play_inhibit"));

    set("play", 1.0);
    expectHeld("play");
    EXPECT_EQ(1, confirmations.size());
    EXPECT_EQ(m_sGroup1, confirmations.first().first().toString());

    guard.confirmPlay();
    EXPECT_EQ(0.0, get("crate_play_inhibit"));
    EXPECT_EQ(1.0, get("play"));
    ProcessBuffer();
    EXPECT_FALSE(rendersSilence());
    EXPECT_LT(0.0, get("playposition"));
    EXPECT_EQ(1, confirmations.size());

    // A new load holds again; letting go of the download clears it
    set("play", 0.0);
    guard.attach(download);
    EXPECT_EQ(1.0, get("crate_play_inhibit"));
    guard.detach();
    EXPECT_EQ(0.0, get("crate_play_inhibit"));
    set("play", 1.0);
    EXPECT_EQ(1.0, get("play"));
    EXPECT_EQ(1, confirmations.size());
}

} // namespace
