#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <memory>

#include "crate/cache/progressivedownload.h"
#include "crate/cache/progressiveregistry.h"
#include "library/export/trackexportworker.h"
#include "test/trackexport_test.h"
#include "track/track.h"

// Plan F4b, decision 6 (Diego, 2026-11-29): exports use whole files only.
// "Export Track Files" copies a file without opening it, so it skips
// a track whose progressive download is under way, as it skips a file it
// cannot reach: the other tracks are exported, and the count leaves it out.

namespace {

using crate::cache::ProgressiveDownload;
using crate::cache::ProgressiveRegistry;

class TrackExportWholeFilesTest : public testing::Test {
  protected:
    void SetUp() override {
        ASSERT_TRUE(m_sourceDir.isValid());
        ASSERT_TRUE(m_exportDir.isValid());
        ASSERT_TRUE(m_laterExportDir.isValid());
        m_downloading = writeFile(QStringLiteral("downloading.flac"));
        m_whole = writeFile(QStringLiteral("whole.flac"));
    }

    void TearDown() override {
        ProgressiveRegistry::instance().remove(m_downloading);
    }

    QString writeFile(const QString& name) const {
        const QString path = QDir(m_sourceDir.path()).filePath(name);
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly));
        file.write(QByteArray(1000, 'x'));
        return path;
    }

    /// Exports both tracks to `dir`; returns how many the worker counted.
    int exportBoth(const QTemporaryDir& dir) {
        TrackPointerList tracks;
        tracks.append(Track::newTemporary(m_downloading));
        tracks.append(Track::newTemporary(m_whole));
        TrackExportWorker worker(dir.path(), tracks);
        FakeOverwriteAnswerer answerer(&worker);
        worker.run();
        EXPECT_TRUE(worker.errorMessage().isEmpty());
        EXPECT_EQ(answerer.currentProgress(), answerer.currentProgressCount());
        return answerer.currentProgressCount();
    }

    static bool exported(const QTemporaryDir& dir, const QString& name) {
        return QFileInfo::exists(QDir(dir.path()).filePath(name));
    }

    QTemporaryDir m_sourceDir;
    QTemporaryDir m_exportDir;
    QTemporaryDir m_laterExportDir;
    QString m_downloading;
    QString m_whole;
};

TEST_F(TrackExportWholeFilesTest, SkipsATrackThatIsStillDownloading) {
    ProgressiveDownload::Options options;
    options.path = m_downloading;
    options.byteLength = 1000;
    auto pDownload = std::make_shared<ProgressiveDownload>(options);
    ProgressiveRegistry::instance().add(m_downloading, pDownload);
    ASSERT_TRUE(ProgressiveRegistry::instance().isDownloading(m_downloading));

    EXPECT_EQ(1, exportBoth(m_exportDir));
    EXPECT_FALSE(exported(m_exportDir, QStringLiteral("downloading.flac")));
    EXPECT_TRUE(exported(m_exportDir, QStringLiteral("whole.flac")));

    // Once its download is gone, its file is exported like any other
    pDownload.reset();
    ASSERT_FALSE(ProgressiveRegistry::instance().isDownloading(m_downloading));
    EXPECT_EQ(2, exportBoth(m_laterExportDir));
    EXPECT_TRUE(exported(m_laterExportDir, QStringLiteral("downloading.flac")));
}

} // namespace
