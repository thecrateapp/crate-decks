#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <algorithm>
#include <djinterop/djinterop.hpp>
#include <memory>
#include <string>
#include <vector>

#include "crate/appidentity.h"
#include "crate/cache/progressivedownload.h"
#include "crate/cache/progressiveregistry.h"
#include "library/export/engineprimeexportjob.h"
#include "library/export/engineprimeexportrequest.h"
#include "library/trackset/crate/crate.h"
#include "test/librarytest.h"
#include "track/track.h"

// Plan F4b, decision 6 (Diego, 2026-11-29): exports use whole files only.
// The Engine DJ export copies a track's file without opening it, so it skips
// a track whose progressive download is under way: its file is not copied,
// the Engine database does not list it, and the crates and playlists that
// hold it are exported without it.

namespace {

using crate::cache::ProgressiveDownload;
using crate::cache::ProgressiveRegistry;
namespace e = djinterop::engine;

constexpr int kWaitMs = 30000;

const std::string kRootCrateName = std::string(crate::kApplicationName) + " Crates";
const std::string kRootPlaylistName = std::string(crate::kApplicationName) + " Playlists";

class EnginePrimeExportWholeFilesTest : public LibraryTest {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_sourceDir.isValid());
        ASSERT_TRUE(m_engineDir.isValid());
        const QString flac = MixxxTest::getOrInitTestDir().filePath(
                QStringLiteral("id3-test-data/cover-test-øé~ł€˚.flac"));
        m_whole = QDir(m_sourceDir.path()).filePath(QStringLiteral("whole.flac"));
        m_downloading = QDir(m_sourceDir.path()).filePath(QStringLiteral("downloading.flac"));
        ASSERT_TRUE(QFile::copy(flac, m_whole));
        ASSERT_TRUE(QFile::copy(flac, m_downloading));
    }

    void TearDown() override {
        ProgressiveRegistry::instance().remove(m_downloading);
    }

    /// The relative paths of the tracks of `tracks`.
    static std::vector<std::string> pathsOf(const std::vector<djinterop::track>& tracks) {
        std::vector<std::string> paths;
        for (const djinterop::track& track : tracks) {
            paths.push_back(QFileInfo(QString::fromStdString(track.relative_path()))
                            .fileName()
                            .toStdString());
        }
        std::sort(paths.begin(), paths.end());
        return paths;
    }

    QTemporaryDir m_sourceDir;
    QTemporaryDir m_engineDir;
    QString m_whole;
    QString m_downloading;
};

TEST_F(EnginePrimeExportWholeFilesTest, SkipsATrackThatIsStillDownloading) {
    const TrackPointer pWhole = getOrAddTrackByLocation(m_whole);
    const TrackPointer pDownloading = getOrAddTrackByLocation(m_downloading);
    ASSERT_NE(nullptr, pWhole);
    ASSERT_NE(nullptr, pDownloading);
    const TrackId whole = pWhole->getId();
    const TrackId downloading = pDownloading->getId();
    ASSERT_TRUE(whole.isValid());
    ASSERT_TRUE(downloading.isValid());

    // Both in a crate and in a playlist
    Crate crate;
    crate.setName(QStringLiteral("Set"));
    CrateId crateId;
    ASSERT_TRUE(internalCollection()->insertCrate(crate, &crateId));
    ASSERT_TRUE(internalCollection()->addCrateTracks(crateId, {downloading, whole}));
    PlaylistDAO& playlists = internalCollection()->getPlaylistDAO();
    const int playlistId = playlists.createPlaylist(QStringLiteral("Warm-up"));
    ASSERT_LE(0, playlistId);
    ASSERT_TRUE(playlists.appendTracksToPlaylist({downloading, whole}, playlistId));

    // Its file is still on its way
    ProgressiveDownload::Options options;
    options.path = m_downloading;
    options.byteLength = QFileInfo(m_downloading).size();
    const auto pDownload = std::make_shared<ProgressiveDownload>(options);
    ProgressiveRegistry::instance().add(m_downloading, pDownload);
    ASSERT_TRUE(ProgressiveRegistry::instance().isDownloading(m_downloading));

    auto pRequest = QSharedPointer<mixxx::EnginePrimeExportRequest>::create();
    pRequest->engineLibraryDbDir = QDir(QDir(m_engineDir.path()).filePath("Engine Library"));
    pRequest->musicFilesDir = QDir(QDir(m_engineDir.path()).filePath("Music"));
    pRequest->exportSchemaVersion = e::latest_schema;
    pRequest->crateIdsToExport = {crateId};
    pRequest->playlistIdsToExport = {playlistId};
    mixxx::EnginePrimeExportJob job(nullptr, trackCollectionManager(), pRequest);
    QSignalSpy completed(&job, &mixxx::EnginePrimeExportJob::completed);
    QSignalSpy failed(&job, &mixxx::EnginePrimeExportJob::failed);
    job.start();
    ASSERT_TRUE(QTest::qWaitFor([&] { return !completed.isEmpty() || !failed.isEmpty(); },
            kWaitMs));
    ASSERT_TRUE(job.wait(kWaitMs));
    ASSERT_TRUE(failed.isEmpty()) << failed.first().first().toString().toStdString();

    // Its file is not copied; the whole one is
    const QStringList copied = pRequest->musicFilesDir.entryList(QDir::Files);
    EXPECT_EQ(1, copied.size()) << copied.join(", ").toStdString();
    EXPECT_FALSE(copied.join('\n').contains(QStringLiteral("downloading.flac")));
    EXPECT_TRUE(copied.join('\n').contains(QStringLiteral("whole.flac")));

    // Nor is it in the database, its root crate, the crate or the playlist
    const djinterop::database db =
            e::load_database(pRequest->engineLibraryDbDir.path().toStdString());
    const std::vector<std::string> wholeOnly = pathsOf(db.tracks());
    ASSERT_EQ(1u, wholeOnly.size());
    EXPECT_NE(std::string::npos, wholeOnly.front().find("whole.flac"));
    const auto rootCrate = db.root_crate_by_name(kRootCrateName);
    ASSERT_TRUE(rootCrate);
    EXPECT_EQ(wholeOnly, pathsOf(rootCrate->tracks()));
    const auto setCrate = rootCrate->sub_crate_by_name("Set");
    ASSERT_TRUE(setCrate);
    EXPECT_EQ(wholeOnly, pathsOf(setCrate->tracks()));
    const auto rootPlaylist = db.root_playlist_by_name(kRootPlaylistName);
    ASSERT_TRUE(rootPlaylist);
    const auto warmUp = rootPlaylist->sub_playlist_by_name("Warm-up");
    ASSERT_TRUE(warmUp);
    EXPECT_EQ(wholeOnly, pathsOf(warmUp->tracks()));
}

} // namespace
