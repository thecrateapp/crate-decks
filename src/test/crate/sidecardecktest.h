#pragma once

// A signal path with decks that play stem sidecars (plan ST6.PR1): three
// main decks with their stem channels, a preview deck, and helpers that write
// an original and its sidecar.

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <functional>
#include <numbers>
#include <vector>

#include "control/controlobject.h"
#include "crate/stems/stemsidecar.h"
#include "mixer/deck.h"
#include "sources/soundsourceproxy.h"
#include "test/crate/wavwriter.h"
#include "test/signalpathtest.h"
#include "track/track.h"

namespace crate::test {

/// Music-like enough: a few partials and a pseudo-random part, 16-bit.
inline int musicSample(SINT frame, int channel, int sampleRate) {
    const double t = static_cast<double>(frame) / sampleRate;
    const double tone = 0.3 * std::sin(2.0 * std::numbers::pi * 110.0 * t) +
            0.2 * std::sin(2.0 * std::numbers::pi * (440.0 + 3.0 * channel) * t);
    const quint32 noise = static_cast<quint32>(frame) * 2654435761u ^
            static_cast<quint32>(channel) * 40503u;
    return static_cast<int>(std::lround(tone * 32767.0)) +
            static_cast<int>(noise % 4001u) - 2000;
}

/// Writes the sidecar of `original` as a separation would: `stem(row,
/// frame)` is row `row` (drums left and right, bass, other, vocals) of the
/// stems at 44.1 kHz, of which `stemFrames` there are. `other` is not read.
inline void writeSidecar(const QString& original,
        SINT stemFrames,
        const std::function<float(int row, SINT frame)>& stem) {
    const TrackPointer pTrack = Track::newTemporary(original);
    StemSidecarWriter::Options options;
    options.pTrack = pTrack;
    options.sourceRevision = QString(64, QLatin1Char('a'));
    StemSidecarWriter writer(options);
    const auto pSource = SoundSourceProxy(pTrack).openAudioSource();
    ASSERT_NE(nullptr, pSource);
    StemSeparationSource source;
    source.originalSampleRate = static_cast<int>(pSource->getSignalInfo().getSampleRate());
    source.originalChannelCount = 2;
    source.originalFrames = pSource->frameIndexRange().length();
    source.frames = stemFrames;
    pSource->close();
    QString error;
    ASSERT_TRUE(writer.begin(source, &error)) << error.toStdString();
    constexpr SINT kBlock = 4096;
    for (SINT first = 0; first < stemFrames; first += kBlock) {
        const SINT count = std::min(kBlock, stemFrames - first);
        std::vector<float> rows(static_cast<std::size_t>(8 * count));
        for (int row = 0; row < 8; ++row) {
            for (SINT i = 0; i < count; ++i) {
                rows[static_cast<std::size_t>(row * count + i)] = stem(row, first + i);
            }
        }
        ASSERT_TRUE(writer.write(first, count, rows, &error)) << error.toStdString();
    }
    ASSERT_TRUE(writer.finish(&error)) << error.toStdString();
    ASSERT_EQ(0, writer.clippedSamples());
}

class SidecarDeckTest : public BaseSignalPathTest {
  protected:
    void SetUp() override {
        BaseSignalPathTest::SetUp();
        ASSERT_TRUE(m_dir.isValid());
        // The stem channels PlayerManager gives each main deck
        for (EngineDeck* pDeck : {m_pChannel1, m_pChannel2, m_pChannel3}) {
            for (int stem = 0; stem < mixxx::kMaxSupportedStems; ++stem) {
                const ChannelHandleAndGroup handle = m_pEngineMixer->registerChannelGroup(
                        EngineDeck::getGroupForStem(pDeck->getGroup(), stem));
                pDeck->addStemHandle(handle);
                m_pEffectsManager->addStem(handle);
                // Their quick effects off, as upstream's stem tests do
                ControlObject::set(ConfigKey(QStringLiteral("[QuickEffectRack1_%1]")
                                                     .arg(handle.name()),
                                           QStringLiteral("enabled")),
                        0.0);
            }
        }
    }

    static QString stemGroup(const QString& deckGroup, int stem) {
        return EngineDeck::getGroupForStem(deckGroup, stem);
    }

    /// Loads the track and waits until the player has it, with the events
    /// that carry the load to the main thread.
    void loadAndWait(BaseTrackPlayerImpl* pPlayer, const TrackPointer& pTrack) {
        bool loaded = false;
        const QMetaObject::Connection connection = QObject::connect(pPlayer,
                &BaseTrackPlayer::newTrackLoaded,
                pPlayer,
                [&loaded, &pTrack](const TrackPointer& pLoaded) { // clazy:exclude=lambda-in-connect
                    loaded = loaded || pLoaded == pTrack;
                });
        pPlayer->slotEjectTrack(1.0);
        pPlayer->slotLoadTrack(pTrack, mixxx::StemChannelSelection(), false);
        waitFor([&loaded] { return loaded; });
        QObject::disconnect(connection);
        ASSERT_TRUE(loaded) << "the track did not load";
    }

    /// Processes the engine and the events until `done`, for up to
    /// `timeoutMs`.
    void waitFor(const std::function<bool()>& done, int timeoutMs = 5000) {
        QElapsedTimer timer;
        timer.start();
        while (!done() && timer.elapsed() < timeoutMs) {
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 1);
            // About real time: a playing deck must not reach its end
            QTest::qSleep(2);
            ProcessBuffer();
        }
    }

    /// Plays deck 1 from its start and returns the main mix of `buffers`
    /// buffers, about as fast as real time. It plays them once unrecorded
    /// first: the reader keeps those chunks, so that the recorded pass cannot
    /// run past what is read, and play silence, on a slow runner.
    std::vector<float> renderDeck1FromStart(int buffers) {
        playDeck1FromStart(buffers);
        QTest::qSleep(100);
        return playDeck1FromStart(buffers);
    }

    std::vector<float> playDeck1FromStart(int buffers) {
        m_pChannel1->getEngineBuffer()->queueNewPlaypos(
                mixxx::audio::FramePos(0), EngineBuffer::SEEK_STANDARD);
        ControlObject::set(ConfigKey(m_sGroup1, QStringLiteral("play")), 1.0);
        std::vector<float> rendered;
        for (int i = 0; i < buffers; ++i) {
            // As in real time, the reader decodes ahead between buffers;
            // without it, the engine runs past what is read and plays silence
            QTest::qSleep(3);
            ProcessBuffer();
            const std::span<const CSAMPLE> buffer = m_pEngineMixer->getMainBuffer();
            rendered.insert(rendered.end(), buffer.begin(), buffer.end());
        }
        ControlObject::set(ConfigKey(m_sGroup1, QStringLiteral("play")), 0.0);
        // The stop takes effect, so that the next play starts clean
        ProcessBuffer();
        return rendered;
    }

    QTemporaryDir m_dir;
};

} // namespace crate::test
