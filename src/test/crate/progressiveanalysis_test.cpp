// Upstream's analysis of a track that plays while it downloads (plan
// F4b.PR3, decision 4): it waits until the download is complete, so it never
// competes with the deck for the download's connection. Beats, key and cues
// come from Crate meanwhile.

#include <gtest/gtest.h>

#include <QSignalSpy>
#include <QTest>
#include <memory>

#include "analyzer/trackanalysisscheduler.h"
#include "crate/cache/progressivedownload.h"
#include "crate/cache/progressiveregistry.h"
#include "library/trackcollectionmanager.h"
#include "test/crate/progressivetestfixture.h"
#include "test/librarytest.h"
#include "track/track.h"

namespace {

using crate::cache::ProgressiveDownload;
using crate::cache::ProgressiveRegistry;
using crate::test::ProgressiveTestServer;

constexpr qint64 kKiB = 1024;
constexpr qint64 kHead = 64 * kKiB;
constexpr qint64 kTail = 64 * kKiB;
/// Far longer than the analysis of a short test file takes.
constexpr int kAnalysisMs = 5000;

class LibraryEnvironment : public TrackAnalysisSchedulerEnvironment {
  public:
    explicit LibraryEnvironment(TrackCollectionManager* pCollection)
            : m_pCollection(pCollection) {
    }
    TrackPointer loadTrackById(TrackId trackId) const override {
        return m_pCollection->getTrackById(trackId);
    }

  private:
    TrackCollectionManager* const m_pCollection;
};

class ProgressiveAnalysisTest : public LibraryTest {
  protected:
    void SetUp() override {
        crate::cache::resetReadersAbortedForTest();
    }
    void TearDown() override {
        if (!m_path.isEmpty()) {
            ProgressiveRegistry::instance().remove(m_path);
        }
        crate::cache::resetReadersAbortedForTest();
    }

    TrackAnalysisScheduler::Pointer analyzer() {
        return TrackAnalysisScheduler::createInstance(
                std::make_unique<LibraryEnvironment>(trackCollectionManager()),
                1,
                dbConnectionPooler(),
                config(),
                AnalyzerModeFlags::WithWaveform);
    }

    ProgressiveTestServer m_crate;
    QString m_path;
};

TEST_F(ProgressiveAnalysisTest, AnalysisWaitsForTheCompleteDownload) {
    m_path = m_crate.targetPath(QStringLiteral("track.flac"));
    const auto pDownload = m_crate.start(getTestFile(u".flac"),
            QStringLiteral("track.flac"),
            kHead,
            kTail);
    ASSERT_NE(nullptr, pDownload);
    ProgressiveRegistry::instance().add(m_path, pDownload);
    ASSERT_TRUE(m_crate.serveHeadAndTail(*pDownload, kHead, kTail));
    const TrackPointer pTrack =
            trackCollectionManager()->getOrAddTrack(TrackRef::fromFilePath(m_path));
    ASSERT_NE(nullptr, pTrack);
    ASSERT_TRUE(pTrack->getId().isValid());

    // The download stalls: an analysis that read the file would wait
    TrackAnalysisScheduler::Pointer pAnalyzer = analyzer();
    QSignalSpy finished(pAnalyzer.get(), &TrackAnalysisScheduler::finished);
    ASSERT_TRUE(pAnalyzer->scheduleTrack(pTrack->getId()));
    pAnalyzer->resume();
    ASSERT_TRUE(finished.wait(kAnalysisMs));
    EXPECT_TRUE(pTrack->getWaveform().isNull() || pTrack->getWaveform()->getCompletion() <= 0);
    EXPECT_NE(ProgressiveDownload::State::Complete, pDownload->state());
    pAnalyzer.reset();

    // Complete: analysed as any file
    ASSERT_TRUE(m_crate.pumpUntil(
            [&] { return pDownload->state() == ProgressiveDownload::State::Complete; },
            256 * kKiB));
    pAnalyzer = analyzer();
    QSignalSpy finishedAgain(pAnalyzer.get(), &TrackAnalysisScheduler::finished);
    ASSERT_TRUE(pAnalyzer->scheduleTrack(pTrack->getId()));
    pAnalyzer->resume();
    ASSERT_TRUE(finishedAgain.wait(kAnalysisMs));
    ASSERT_FALSE(pTrack->getWaveform().isNull());
    EXPECT_GT(pTrack->getWaveform()->getCompletion(), 0);
}

} // namespace
