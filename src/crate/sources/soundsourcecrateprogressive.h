#pragma once

#include <QFile>
#include <memory>

#include "crate/cache/progressivedownload.h"
#include "sources/soundsourceffmpeg.h"

struct AVIOContext;

namespace crate::cache {
class ProgressiveRegistry;
} // namespace crate::cache

namespace crate::sources {

/// Plays a track while it downloads (design D14, plan F4b.PR2): FFmpeg reads
/// the file of a ProgressiveDownload through an AVIOContext of its own,
/// whose read waits for the bytes that are not there yet and whose seek
/// never waits.
///
/// - It only opens a file that the ProgressiveRegistry names, while its
///   download is not complete, and only on a thread that reads for a deck
///   or an analyzer (crate::cache::ReaderAbortScope): never on the main
///   thread, which is where the download runs, nor for stem jobs and
///   exports, which take whole files only. Else open() says
///   OpenResult::Aborted: the next provider opens a file that is not
///   downloading, and SoundSourceProxy gives up on one that is (plan
///   F4b.PR3, decisions 1 and 6).
/// - Never a short read: a read of bytes that are not there waits, because
///   the deck's reader (CachingReaderWorker) shrinks the readable range of a
///   track for good after a short one. The size of the file (AVSEEK_SIZE) is
///   the download's, not what is on disk.
/// - A read stops waiting when the reading thread's abort flag says so
///   (crate::cache::ReaderAbortScope: eject, another track, quit), or when
///   the download fails; close() does not stop it.
/// - If the download restarts (the file changed on the server) what was read
///   is of the old file: every read fails from then on, and the track has to
///   be opened again.
class SoundSourceCrateProgressive : public mixxx::SoundSourceFFmpeg {
  public:
    SoundSourceCrateProgressive(const QUrl& url, const cache::ProgressiveRegistry* pRegistry);
    ~SoundSourceCrateProgressive() override;

    void close() override;

  protected:
    OpenResult tryOpen(OpenMode mode, const OpenParams& params) override;
    AVFormatContext* openInputContext() override;

  private:
    static int readPacket(void* pOpaque, uint8_t* pBuffer, int size);
    static int64_t seekPacket(void* pOpaque, int64_t offset, int whence);
    int read(uint8_t* pBuffer, int size);
    int64_t seek(int64_t offset, int whence);
    /// Whether the download restarted since the file was opened.
    bool isStale();
    void freeIoContext();

    const cache::ProgressiveRegistry* const m_pRegistry;
    std::shared_ptr<cache::ProgressiveDownload> m_pDownload;
    /// Stops the waits of the reading thread, with its abort flag.
    cache::CancelToken m_cancel;
    quint64 m_generation = 0;
    qint64 m_size = -1;
    bool m_stale = false;
    QFile m_file;
    qint64 m_position = 0;
    AVIOContext* m_pIoContext = nullptr;
};

/// The provider of SoundSourceCrateProgressive: the first one for FLAC, for
/// AAC and ALAC in M4A, and for Opus (SoundSourceProviderPriority::Highest),
/// which hands every file it does not read to the next one. MP3 is not
/// read while it downloads (plan F4b, F0 Q17).
class SoundSourceProviderCrateProgressive : public mixxx::SoundSourceProvider {
  public:
    static const QString kDisplayName;

    /// The application's registry by default.
    explicit SoundSourceProviderCrateProgressive(
            const cache::ProgressiveRegistry* pRegistry = nullptr);

    QString getDisplayName() const override {
        return kDisplayName;
    }
    QStringList getSupportedFileTypes() const override;
    mixxx::SoundSourceProviderPriority getPriorityHint(
            const QString& supportedFileType) const override;
    mixxx::SoundSourcePointer newSoundSource(const QUrl& url) override;

  private:
    const cache::ProgressiveRegistry* const m_pRegistry;
};

} // namespace crate::sources
