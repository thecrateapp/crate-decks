#include "crate/library/cratetrackpreparer.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QTemporaryDir>

#include "library/coverart.h"
#include "library/trackcollectionmanager.h"
#include "test/librarytest.h"
#include "track/track.h"

namespace {

using crate::library::addFileToLibrary;
using crate::library::prepareTrackForLibrary;
using crate::library::readCoverFromFile;

const QString kTrackFile = QStringLiteral("id3-test-data/cover-test-øé~ł€˚-png.mp3");

class CrateTrackPreparerTest : public LibraryTest {
  protected:
    /// A copy of the test file with an embedded cover, outside the library.
    QString newFile(const QString& name) {
        const QString path = m_dir.filePath(name);
        EXPECT_TRUE(QFile::copy(getTestDir().filePath(kTrackFile), path));
        return path;
    }

    QTemporaryDir m_dir;
};

// The deck takes a new file once its tags are read: its embedded cover, most
// of what reading the file takes, is read after, into the same track.
TEST_F(CrateTrackPreparerTest, ReadsTheTagsFirstAndTheCoverAfter) {
    const QString path = newFile(QStringLiteral("new.mp3"));

    TrackPointer pPrepared = prepareTrackForLibrary(path, SyncTrackMetadataParams());
    ASSERT_NE(nullptr, pPrepared);
    EXPECT_TRUE(pPrepared->getSourceSynchronizedAt().isValid());
    EXPECT_FALSE(pPrepared->getTitle().isEmpty());
    EXPECT_EQ(CoverInfo::UNKNOWN, pPrepared->getCoverInfo().source);
    EXPECT_FALSE(pPrepared->getCoverInfo().hasImage());

    // Added without looking for the cover either
    const TrackPointer pTrack = addFileToLibrary(trackCollectionManager(), path);
    ASSERT_NE(nullptr, pTrack);
    EXPECT_EQ(pPrepared, pTrack);
    EXPECT_TRUE(pTrack->getId().isValid());
    EXPECT_EQ(CoverInfo::UNKNOWN, pTrack->getCoverInfo().source);
    pPrepared.reset();

    readCoverFromFile(pTrack);
    EXPECT_EQ(CoverInfo::GUESSED, pTrack->getCoverInfo().source);
    EXPECT_EQ(CoverInfo::METADATA, pTrack->getCoverInfo().type);
    EXPECT_FALSE(pTrack->getCoverInfo().imageDigest().isEmpty());
}

// A cover the user chose, or one looked for already, stays.
TEST_F(CrateTrackPreparerTest, KeepsACoverThatIsThere) {
    const QString path = newFile(QStringLiteral("chosen.mp3"));
    const TrackPointer pTrack = getOrAddTrackByLocation(path);
    ASSERT_NE(nullptr, pTrack);
    CoverInfoRelative chosen;
    chosen.source = CoverInfo::USER_SELECTED;
    chosen.type = CoverInfo::FILE;
    chosen.coverLocation = QStringLiteral("folder.jpg");
    pTrack->setCoverInfo(chosen);

    readCoverFromFile(pTrack);
    EXPECT_EQ(chosen, pTrack->getCoverInfo());
}

} // namespace
