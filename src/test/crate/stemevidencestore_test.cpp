// Local stem evidence for the refinement of plan ST7: the levels of the
// stems a deck plays, from the track's stem sidecar.

#include "crate/smartmix/stemevidencestore.h"

#include <gtest/gtest.h>

#include <QSignalSpy>
#include <QTemporaryDir>
#include <atomic>
#include <cmath>
#include <memory>
#include <numbers>
#include <vector>

#include "crate/stems/stemsidecar.h"
#include "sources/soundsourceproxy.h"
#include "test/crate/wavwriter.h"
#include "test/mixxxtest.h"
#include "test/soundsourceproviderregistration.h"
#include "track/track.h"

namespace {

using crate::StemAnalysis;
using crate::StemEvidence;
using crate::StemEvidenceStore;
using Stem = StemEvidence::Stem;

constexpr int kRate = 44100;
constexpr SINT kFrames = 4 * kRate;

class CrateStemEvidenceStoreTest : public MixxxTest, SoundSourceProviderRegistration {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_dir.isValid());
    }

    /// A 4 s track whose stems are drums for 2 s, then vocals: its WAV, and
    /// its sidecar written as a separation would.
    QString trackWithStems() {
        const QString original = m_dir.filePath(QStringLiteral("track.wav"));
        crate::test::writeWav(original, kRate, kFrames, [](SINT frame, int) {
            return static_cast<int>(std::lround(
                    8000.0 * std::sin(2.0 * std::numbers::pi * 220.0 * frame / kRate)));
        });
        const TrackPointer pTrack = Track::newTemporary(original);
        crate::StemSidecarWriter::Options options;
        options.pTrack = pTrack;
        options.sourceRevision = QString(64, QLatin1Char('a'));
        crate::StemSidecarWriter writer(options);
        crate::StemSeparationSource source;
        source.originalSampleRate = kRate;
        source.originalChannelCount = 2;
        source.originalFrames = kFrames;
        source.frames = kFrames;
        QString error;
        EXPECT_TRUE(writer.begin(source, &error)) << error.toStdString();
        constexpr SINT kBlock = 4096;
        for (SINT first = 0; first < kFrames; first += kBlock) {
            const SINT count = std::min(kBlock, kFrames - first);
            std::vector<float> stems(static_cast<std::size_t>(8 * count), 0.0f);
            for (SINT i = 0; i < count; ++i) {
                const SINT frame = first + i;
                const float tone = static_cast<float>(
                        0.25 * std::sin(2.0 * std::numbers::pi * 110.0 * frame / kRate));
                // Rows: drums L R, bass L R, other L R, vocals L R
                const int row = frame < 2 * kRate ? 0 : 6;
                stems[static_cast<std::size_t>(row * count + i)] = tone;
                stems[static_cast<std::size_t>((row + 1) * count + i)] = tone;
            }
            EXPECT_TRUE(writer.write(first, count, stems, &error)) << error.toStdString();
        }
        EXPECT_TRUE(writer.finish(&error)) << error.toStdString();
        return original;
    }

    QTemporaryDir m_dir;
};

TEST_F(CrateStemEvidenceStoreTest, AnalysesTheStemsOfASidecar) {
    const QString original = trackWithStems();
    QString error;
    const auto analysis =
            crate::analyzeStemSidecar(crate::StemSidecar::pathFor(original), &error);
    ASSERT_TRUE(analysis.has_value()) << error.toStdString();
    EXPECT_EQ(4000, analysis->durationMs);
    EXPECT_EQ(16, analysis->levels[0].size());
    // A tone at a quarter of full scale: about -15 dBFS
    EXPECT_NEAR(crate::encodeStemLevel(20.0 * std::log10(0.25 / std::numbers::sqrt2)),
            static_cast<quint8>(analysis->levels[0][2]),
            2);
    EXPECT_EQ(0, static_cast<quint8>(analysis->levels[0][12]));
    EXPECT_EQ(0, static_cast<quint8>(analysis->levels[3][2]));

    const auto evidence = StemEvidence::fromAnalysis(*analysis);
    ASSERT_TRUE(evidence.has_value());
    EXPECT_TRUE(evidence->present(Stem::Drums, 500.0));
    EXPECT_FALSE(evidence->present(Stem::Drums, 3500.0));
    EXPECT_FALSE(evidence->present(Stem::Vocals, 500.0));
    EXPECT_TRUE(evidence->present(Stem::Vocals, 3500.0));
    EXPECT_FALSE(evidence->present(Stem::Bass, 500.0));

    EXPECT_FALSE(crate::analyzeStemSidecar(original, &error).has_value());
}

TEST_F(CrateStemEvidenceStoreTest, KnowsATrackFromItsValidSidecar) {
    const TrackPointer pTrack = Track::newTemporary(trackWithStems());
    StemEvidenceStore store;
    QSignalSpy ready(&store, &StemEvidenceStore::ready);
    EXPECT_FALSE(store.evidence(pTrack).has_value());
    ASSERT_TRUE(ready.wait(10000));
    EXPECT_EQ(pTrack->getLocation(), ready.first().first().toString());
    const auto evidence = store.evidence(pTrack);
    ASSERT_TRUE(evidence.has_value());
    EXPECT_TRUE(evidence->present(Stem::Vocals, 3500.0));

    // A track without a sidecar has none, and nothing is asked
    const QString other = m_dir.filePath(QStringLiteral("other.wav"));
    crate::test::writeWav(other, kRate, kRate, [](SINT, int) { return 0; });
    EXPECT_FALSE(store.evidence(Track::newTemporary(other)).has_value());
    EXPECT_FALSE(ready.wait(200));
    EXPECT_EQ(1, ready.size());
}

TEST_F(CrateStemEvidenceStoreTest, AnalysesEachStemsOnceAndKeepsTheLastTracks) {
    auto pCalls = std::make_shared<std::atomic<int>>(0);
    QHash<QString, QString> keys;
    StemEvidenceStore::Options options;
    options.capacity = 2;
    options.stemsKey = [&keys](const TrackPointer& pTrack) {
        return keys.value(pTrack->getLocation());
    };
    options.analyze = [pCalls](const TrackPointer&) {
        ++*pCalls;
        StemAnalysis analysis;
        analysis.durationMs = 1000;
        for (QByteArray& levels : analysis.levels) {
            levels = QByteArray(4, static_cast<char>(200));
        }
        return std::optional<StemAnalysis>(analysis);
    };
    StemEvidenceStore store(options);
    QSignalSpy ready(&store, &StemEvidenceStore::ready);
    const TrackPointer pA = Track::newTemporary(QStringLiteral("/music/a.flac"));
    const TrackPointer pB = Track::newTemporary(QStringLiteral("/music/b.flac"));
    const TrackPointer pC = Track::newTemporary(QStringLiteral("/music/c.flac"));
    keys.insert(pA->getLocation(), QStringLiteral("a1"));
    keys.insert(pB->getLocation(), QStringLiteral("b1"));
    keys.insert(pC->getLocation(), QStringLiteral("c1"));
    const auto known = [&](const TrackPointer& pTrack) {
        if (store.evidence(pTrack)) {
            return true;
        }
        EXPECT_TRUE(ready.wait(5000));
        return store.evidence(pTrack).has_value();
    };

    // Asked twice before it is known: analysed once
    store.prefetch(pA);
    store.prefetch(pA);
    EXPECT_TRUE(known(pA));
    EXPECT_EQ(1, pCalls->load());
    EXPECT_TRUE(known(pA));
    EXPECT_EQ(1, pCalls->load());

    // Stems written again are analysed again
    keys.insert(pA->getLocation(), QStringLiteral("a2"));
    EXPECT_TRUE(known(pA));
    EXPECT_EQ(2, pCalls->load());

    // Two tracks are kept: the least recently used goes
    EXPECT_TRUE(known(pB));
    EXPECT_TRUE(known(pC));
    EXPECT_EQ(4, pCalls->load());
    EXPECT_TRUE(known(pC));
    EXPECT_TRUE(known(pA));
    EXPECT_EQ(5, pCalls->load());
}

} // namespace
