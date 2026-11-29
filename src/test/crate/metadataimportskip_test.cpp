#include <gtest/gtest.h>

#include <QTest>

#include "crate/cache/progressivedownload.h"
#include "crate/cache/progressiveregistry.h"
#include "sources/soundsourceproxy.h"
#include "test/crate/progressivetestfixture.h"
#include "test/mixxxtest.h"
#include "test/soundsourceproviderregistration.h"
#include "track/track.h"

// The tags of a track that is still downloading are not read (F4b.PR2):
// its file is not whole, and its metadata comes from the Crate server
// (crateserver_tracks). Once the download is complete, they are.

namespace {

using crate::cache::ProgressiveDownload;
using crate::cache::ProgressiveRegistry;
using crate::test::ProgressiveTestServer;
using UpdateResult = SoundSourceProxy::UpdateTrackFromSourceResult;
using UpdateMode = SoundSourceProxy::UpdateTrackFromSourceMode;

constexpr qint64 kHead = 64 * 1024;
constexpr qint64 kTail = 64 * 1024;

class MetadataImportSkipTest : public MixxxTest, public SoundSourceProviderRegistration {
  protected:
    void TearDown() override {
        ProgressiveRegistry::instance().remove(m_path);
    }

    ProgressiveTestServer m_crate;
    QString m_path;
};

TEST_F(MetadataImportSkipTest, ProgressiveTrackSkipsTagImport) {
    const auto pDownload = m_crate.start(
            getTestFile(u".flac"), QStringLiteral("downloading.flac"), kHead, kTail);
    m_path = m_crate.targetPath(QStringLiteral("downloading.flac"));
    ProgressiveRegistry::instance().add(m_path, pDownload);
    // The tags are in the head, which is there
    ASSERT_TRUE(m_crate.serveHeadAndTail(*pDownload, kHead, kTail));

    const TrackPointer pDownloading = Track::newTemporary(m_path);
    EXPECT_EQ(UpdateResult::NotUpdated,
            SoundSourceProxy(pDownloading)
                    .updateTrackFromSource(UpdateMode::Once, SyncTrackMetadataParams{}));
    EXPECT_FALSE(pDownloading->getSourceSynchronizedAt().isValid());
    EXPECT_TRUE(pDownloading->getTitle().isEmpty());

    // Whole: its tags are read like any other file's
    ASSERT_TRUE(m_crate.pumpUntil(
            [&] { return pDownload->state() == ProgressiveDownload::State::Complete; },
            64 * 1024));
    const TrackPointer pComplete = Track::newTemporary(m_path);
    EXPECT_EQ(UpdateResult::MetadataImportedAndUpdated,
            SoundSourceProxy(pComplete)
                    .updateTrackFromSource(UpdateMode::Once, SyncTrackMetadataParams{}));
    EXPECT_FALSE(pComplete->getTitle().isEmpty());
}

} // namespace
