// Decks plays a track's stem sidecar on its main decks (STEM-D9, plan
// ST6.PR1): with no stem touched it sounds like the file, an invalid sidecar
// plays the file, samplers and the preview deck play the file, the waveform
// of the file stays, and each stem has its level.

#include <gtest/gtest.h>

#include <QFile>
#include <QMutex>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>

#include "analyzer/analyzersilence.h"
#include "analyzer/analyzertrack.h"
#include "analyzer/analyzerwaveform.h"
#include "control/controlobject.h"
#include "crate/stems/resampler.h"
#include "crate/stems/sidecarsource.h"
#include "crate/stems/stemsidecar.h"
#include "crate/ui/skin/stemcolors.h"
#include "mixer/previewdeck.h"
#include "mixer/sampler.h"
#include "test/crate/sidecardecktest.h"
#include "waveform/waveform.h"

namespace {

using crate::StemSidecar;
using crate::test::musicSample;
using crate::test::writeSidecar;
using crate::test::writeWav;

constexpr int kRate = 44100;
constexpr SINT kFrames = 3 * kRate;

/// Stems that are three quiet tones: the sidecar's `other` then holds the
/// rest of the music.
float toneStems(int row, SINT frame) {
    if (row == 4 || row == 5) {
        return 0.0f;
    }
    const double t = static_cast<double>(frame) / kRate;
    return static_cast<float>(0.1 * std::sin(2.0 * std::numbers::pi * 70.0 * (row + 1) * t));
}

double maxDifference(const std::vector<float>& a, const std::vector<float>& b) {
    EXPECT_EQ(a.size(), b.size());
    double difference = 0;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        difference = std::max(difference, std::abs(static_cast<double>(a[i]) - b[i]));
    }
    return difference;
}

/// Keeps the warnings logged while it lives, from any thread.
class WarningLog {
  public:
    WarningLog() {
        s_pLog = this;
        m_previous = qInstallMessageHandler(&WarningLog::handle);
    }
    ~WarningLog() {
        qInstallMessageHandler(m_previous);
        s_pLog = nullptr;
    }
    int count(const QString& text) const {
        const QMutexLocker lock(&m_mutex);
        return static_cast<int>(std::count_if(m_warnings.cbegin(),
                m_warnings.cend(),
                [&text](const QString& warning) { return warning.contains(text); }));
    }

  private:
    static void handle(QtMsgType type, const QMessageLogContext& context, const QString& message) {
        WarningLog* pLog = s_pLog;
        if (pLog && type == QtWarningMsg) {
            const QMutexLocker lock(&pLog->m_mutex);
            pLog->m_warnings.append(message);
        }
        if (pLog && pLog->m_previous) {
            pLog->m_previous(type, context, message);
        }
    }

    static inline WarningLog* s_pLog = nullptr;
    QtMessageHandler m_previous = nullptr;
    mutable QMutex m_mutex;
    QStringList m_warnings;
};

class SidecarPlaybackTest : public crate::test::SidecarDeckTest {
  protected:
    QString writeOriginal(const QString& name = QStringLiteral("track.wav")) {
        const QString original = m_dir.filePath(name);
        writeWav(original, kRate, kFrames, [](SINT frame, int channel) {
            return musicSample(frame, channel, kRate);
        });
        return original;
    }

    double stemCount(const QString& group) {
        return ControlObject::get(ConfigKey(group, QStringLiteral("stem_count")));
    }
};

} // namespace

TEST_F(SidecarPlaybackTest, ADeckWithNoStemTouchedPlaysTheOriginal) {
    const QString original = writeOriginal();
    const TrackPointer pTrack = Track::newTemporary(original);
    loadAndWait(m_pMixerDeck1.get(), pTrack);
    ASSERT_EQ(0.0, stemCount(m_sGroup1));
    const std::vector<float> file = renderDeck1FromStart(60);

    writeSidecar(original, kFrames, toneStems);
    loadAndWait(m_pMixerDeck1.get(), pTrack);
    ASSERT_EQ(4.0, stemCount(m_sGroup1));
    EXPECT_EQ(mixxx::audio::ChannelCount::stem(),
            m_pChannel1->getEngineBuffer()->getChannelCount());
    const std::vector<float> stems = renderDeck1FromStart(60);

    // -120 dBFS
    EXPECT_LT(maxDifference(file, stems), 1e-6);
    EXPECT_GT(*std::max_element(stems.begin(), stems.end()), 0.1f) << "it plays at all";

    // The stems take Decks' colours, not upstream's NI defaults
    const std::array<QColor, 4> colours = crate::stemColors();
    for (int stem = 0; stem < 4; ++stem) {
        EXPECT_EQ(static_cast<double>(colours[stem].rgb() & 0xffffff),
                ControlObject::get(ConfigKey(stemGroup(m_sGroup1, stem), QStringLiteral("color"))))
                << "stem " << stem;
    }
}

// STEM-G2 finding 3: a stem may sound where the mix is still silent (its
// stems cancel), so a sidecar's first sound is its mix's, as the file's is.
TEST_F(SidecarPlaybackTest, ASidecarKeepsTheFilesFirstSound) {
    // Half a second of silence, then the music; the drums stem sounds from
    // the start and `other`, the residual, cancels it
    constexpr SINT kSilentFrames = kRate / 2;
    const QString original = m_dir.filePath(QStringLiteral("late-start.wav"));
    writeWav(original, kRate, kFrames, [](SINT frame, int channel) {
        return frame < kSilentFrames ? 0 : musicSample(frame, channel, kRate);
    });
    writeSidecar(original, kFrames, [](int row, SINT frame) {
        if (row > 1) {
            return 0.0f;
        }
        const double t = static_cast<double>(frame) / kRate;
        return static_cast<float>(0.3 * std::sin(2.0 * std::numbers::pi * 110.0 * t));
    });
    // The first sound as the analysis finds it in the file
    std::vector<float> samples(static_cast<std::size_t>(2 * kFrames));
    for (SINT frame = 0; frame < kFrames; ++frame) {
        for (int channel = 0; channel < 2; ++channel) {
            samples[static_cast<std::size_t>(2 * frame + channel)] = static_cast<float>(
                    (frame < kSilentFrames ? 0 : musicSample(frame, channel, kRate)) /
                    32768.0);
        }
    }
    const SINT firstSound = AnalyzerSilence::findFirstSoundInChunk(samples) / 2;
    ASSERT_GE(firstSound, kSilentFrames);
    const auto loadWithFirstSound = [&](SINT frame) {
        const TrackPointer pTrack = Track::newTemporary(original);
        pTrack->createAndAddCue(mixxx::CueType::N60dBSound,
                Cue::kNoHotCue,
                mixxx::audio::FramePos(static_cast<double>(frame)),
                mixxx::audio::kInvalidFramePos);
        loadAndWait(m_pMixerDeck1.get(), pTrack);
        EXPECT_EQ(4.0, stemCount(m_sGroup1));
        renderDeck1FromStart(60);
    };

    WarningLog log;
    loadWithFirstSound(firstSound);
    EXPECT_EQ(0, log.count(QStringLiteral("First sound has been moved")));
    // A first sound that did move is still told
    loadWithFirstSound(firstSound + kRate / 10);
    EXPECT_EQ(1, log.count(QStringLiteral("First sound has been moved")));
}

TEST_F(SidecarPlaybackTest, AnInvalidSidecarFallsBackToTheOriginal) {
    const QString original = writeOriginal();
    writeSidecar(original, kFrames, toneStems);
    // The same music one sample later, as another decoder delay would give
    writeWav(original, kRate, kFrames, [](SINT frame, int channel) {
        return frame == 0 ? 0 : musicSample(frame - 1, channel, kRate);
    });
    const TrackPointer pTrack = Track::newTemporary(original);
    loadAndWait(m_pMixerDeck1.get(), pTrack);
    EXPECT_EQ(0.0, stemCount(m_sGroup1));
    EXPECT_EQ(mixxx::audio::ChannelCount::stereo(),
            m_pChannel1->getEngineBuffer()->getChannelCount());
    EXPECT_FALSE(pTrack->hasStem());
}

TEST_F(SidecarPlaybackTest, ATrackThatLosesItsSidecarLosesItsStems) {
    const QString original = writeOriginal();
    writeSidecar(original, kFrames, toneStems);
    const TrackPointer pTrack = Track::newTemporary(original);
    loadAndWait(m_pMixerDeck1.get(), pTrack);
    ASSERT_EQ(4.0, stemCount(m_sGroup1));

    // The cache evicts it
    ASSERT_TRUE(QFile::remove(StemSidecar::pathFor(original)));
    loadAndWait(m_pMixerDeck1.get(), pTrack);
    EXPECT_EQ(0.0, stemCount(m_sGroup1));
    EXPECT_FALSE(pTrack->hasStem());
}

TEST_F(SidecarPlaybackTest, SamplersAndThePreviewDeckPlayTheOriginal) {
    const QString original = writeOriginal();
    writeSidecar(original, kFrames, toneStems);
    const TrackPointer pTrack = Track::newTemporary(original);

    loadAndWait(m_pPreview1.get(), pTrack);
    EXPECT_EQ(mixxx::audio::ChannelCount::stereo(),
            m_pPreview1->getEngineDeck()->getEngineBuffer()->getChannelCount());

    const auto pSampler = std::make_unique<Sampler>(nullptr,
            m_pConfig,
            m_pEngineMixer.get(),
            m_pEffectsManager.get(),
            EngineChannel::CENTER,
            m_pEngineMixer->registerChannelGroup(m_sSamplerGroup));
    loadAndWait(pSampler.get(), pTrack);
    EXPECT_EQ(mixxx::audio::ChannelCount::stereo(),
            pSampler->getEngineDeck()->getEngineBuffer()->getChannelCount());
}

TEST_F(SidecarPlaybackTest, TheWaveformIsNotReanalysedOnEveryLoad) {
    const QString original = writeOriginal();
    writeSidecar(original, kFrames, toneStems);
    const TrackPointer pTrack = Track::newTemporary(original);
    loadAndWait(m_pMixerDeck1.get(), pTrack);
    ASSERT_TRUE(pTrack->hasStem());

    // The waveform the analyser made of the file, which has no stem data
    pTrack->setWaveform(ConstWaveformPointer(
            new Waveform(kRate, kFrames, 441, -1, 0)));
    pTrack->setWaveformSummary(ConstWaveformPointer(
            new Waveform(kRate, kFrames, 441, 3840, 0)));
    AnalyzerWaveform analyzer(m_pConfig, QSqlDatabase());
    EXPECT_FALSE(analyzer.initialize(AnalyzerTrack(pTrack),
            mixxx::audio::SampleRate(kRate),
            mixxx::audio::ChannelCount::stereo(),
            kFrames));
}

TEST_F(SidecarPlaybackTest, AClickLandsOnTheSameFrameInTheOriginalAndTheSidecar) {
    // A 48 kHz original: the separator's stems go to 44.1 kHz and back
    constexpr int kRate48 = 48000;
    constexpr SINT kFrames48 = 2 * kRate48;
    constexpr SINT kClick = 30001;
    const QString original = m_dir.filePath(QStringLiteral("click.wav"));
    const auto click = [](SINT frame, int /*channel*/) {
        return frame == kClick ? 20000 : 0;
    };
    writeWav(original, kRate48, kFrames48, click);

    // The separation puts the click in the drums
    crate::Resampler resampler(kRate48, 44100, 2);
    std::vector<float> input(static_cast<std::size_t>(2 * kFrames48));
    for (SINT frame = 0; frame < kFrames48; ++frame) {
        const float sample = static_cast<float>(click(frame, 0)) / 32768.0f;
        input[static_cast<std::size_t>(2 * frame)] = sample;
        input[static_cast<std::size_t>(2 * frame + 1)] = sample;
    }
    std::vector<float> drums;
    resampler.process(input, &drums);
    resampler.finish(&drums);
    const SINT stemFrames = static_cast<SINT>(drums.size() / 2);
    writeSidecar(original, stemFrames, [&drums](int row, SINT frame) {
        return row < 2 ? drums[static_cast<std::size_t>(2 * frame + row)] : 0.0f;
    });

    crate::SidecarSource source(StemSidecar::pathFor(original), mixxx::StemChannelSelection());
    ASSERT_EQ(mixxx::AudioSource::OpenResult::Succeeded,
            source.open(mixxx::AudioSource::OpenMode::Strict));
    ASSERT_EQ(kFrames48, source.frameLength());
    mixxx::SampleBuffer buffer(8 * kFrames48);
    const auto readable = source.readSampleFrames(mixxx::WritableSampleFrames(
            source.frameIndexRange(), mixxx::SampleBuffer::WritableSlice(buffer)));
    ASSERT_EQ(kFrames48, readable.frameIndexRange().length());
    SINT drumsPeak = 0;
    SINT mixPeak = 0;
    float mixPeakValue = 0;
    for (SINT frame = 0; frame < kFrames48; ++frame) {
        const float* pFrame = readable.readableData(8 * frame);
        if (std::abs(pFrame[0]) > std::abs(readable.readableData(8 * drumsPeak)[0])) {
            drumsPeak = frame;
        }
        const float mix = pFrame[0] + pFrame[2] + pFrame[4] + pFrame[6];
        if (std::abs(mix) > mixPeakValue) {
            mixPeakValue = std::abs(mix);
            mixPeak = frame;
        }
    }
    EXPECT_LE(std::abs(drumsPeak - kClick), 1) << "the drums' click is at " << drumsPeak;
    EXPECT_EQ(kClick, mixPeak);
    EXPECT_FLOAT_EQ(20000 / 32768.0f, mixPeakValue);
}

TEST_F(SidecarPlaybackTest, EachStemReportsItsOwnLevel) {
    // Loud drums, quiet vocals, no bass and almost nothing else
    const auto drums = [](SINT frame) {
        return 0.5 * std::sin(2.0 * std::numbers::pi * 100.0 * frame / kRate);
    };
    const auto vocals = [](SINT frame) {
        return 0.05 * std::sin(2.0 * std::numbers::pi * 1000.0 * frame / kRate);
    };
    const QString original = m_dir.filePath(QStringLiteral("levels.wav"));
    writeWav(original, kRate, kFrames, [&](SINT frame, int /*channel*/) {
        return static_cast<int>(std::lround((drums(frame) + vocals(frame)) * 32767.0));
    });
    writeSidecar(original, kFrames, [&](int row, SINT frame) {
        return static_cast<float>(row < 2 ? drums(frame) : row >= 6 ? vocals(frame)
                                                                    : 0.0);
    });
    loadAndWait(m_pMixerDeck1.get(), Track::newTemporary(original));
    ASSERT_EQ(4.0, stemCount(m_sGroup1));

    const auto level = [](int stem) {
        return ControlObject::get(ConfigKey(
                stemGroup(m_sGroup1, stem), QStringLiteral("vu_meter")));
    };
    renderDeck1FromStart(60);
    EXPECT_GT(level(0), level(3));
    EXPECT_GT(level(3), level(1));
    EXPECT_GT(level(3), level(2));
    EXPECT_GT(level(3), 0.0);

    // A muted stem has no level, and the others keep theirs
    ControlObject::set(ConfigKey(stemGroup(m_sGroup1, 0), QStringLiteral("mute")), 1.0);
    const double vocalsLevel = level(3);
    renderDeck1FromStart(200);
    EXPECT_LT(level(0), level(3));
    EXPECT_NEAR(vocalsLevel, level(3), 0.05);
}
