#pragma once

#include <QHash>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

namespace crate::cache {

class ProgressiveDownload;

/// The files that are read while they download (design D14, plan F4b.PR2):
/// the path of each, with its ProgressiveDownload. SoundSourceCrateProgressive
/// only opens a path registered here; every other file goes to the usual
/// decoders, and so does a registered one once its download is complete.
///
/// It never keeps a download alive: whoever registers one holds its handle
/// (AudioCache::ensureProgressive()) for as long as it may be read, and a
/// download that went is as good as unregistered. Thread-safe: the decoders
/// look it up on the threads that read.
class ProgressiveRegistry {
  public:
    ProgressiveRegistry() = default;
    ProgressiveRegistry(const ProgressiveRegistry&) = delete;
    ProgressiveRegistry& operator=(const ProgressiveRegistry&) = delete;

    /// The application's, which the sound source provider looks up.
    static ProgressiveRegistry& instance();

    /// From now on `path` is read through `pDownload` (which writes it),
    /// instead of any other download it had.
    void add(const QString& path, const std::shared_ptr<ProgressiveDownload>& pDownload);
    /// `path` is not read through a download any more. With `pDownload`,
    /// only if it is still that one's.
    void remove(const QString& path, const ProgressiveDownload* pDownload = nullptr);
    /// The download that writes `path`; nullptr if none does (any more).
    std::shared_ptr<ProgressiveDownload> find(const QString& path) const;
    /// Whether `path` is registered and its download is not complete: its
    /// file is not whole yet, and only SoundSourceCrateProgressive reads it.
    bool isDownloading(const QString& path) const;

    /// The key of `path`: its absolute, clean form.
    static QString keyOf(const QString& path);

  private:
    mutable QMutex m_mutex;
    QHash<QString, std::weak_ptr<ProgressiveDownload>> m_downloads;
};

/// The file types that are read while they download: FLAC, AAC and ALAC
/// (M4A) and Opus. MP3 downloads whole (plan F4b, F0 Q17).
QStringList progressiveFileTypes();

/// The abort flag of the thread that reads progressive files, for as long
/// as it lives (plan F4b.PR2): a read that waits for bytes stops when it
/// says so, or when abortReaders() is called. The deck readers
/// (CachingReaderWorker) set one that stops on eject, on another track and
/// on quit, and the analyzers one that stops when they stop. A thread
/// without one only stops waiting on quit, or when the download fails.
class ReaderAbortScope {
  public:
    /// `isAborted` is called on this thread while a read waits, every few
    /// milliseconds: it must be quick and never block.
    explicit ReaderAbortScope(std::function<bool()> isAborted);
    ~ReaderAbortScope();
    ReaderAbortScope(const ReaderAbortScope&) = delete;
    ReaderAbortScope& operator=(const ReaderAbortScope&) = delete;

  private:
    const std::function<bool()> m_isAborted;
    const std::function<bool()>* const m_pPrevious;
};

/// Whether a read of the calling thread must stop waiting: its
/// ReaderAbortScope says so, or abortReaders() was called.
bool isReaderAborted();
/// Whether the calling thread has a ReaderAbortScope: it reads for a deck
/// or an analyzer, and stops waiting when it is told to. Only such a thread
/// opens a file still downloading (plan F4b.PR3, decision 6).
bool hasReaderAbortScope();
/// The application quits (the start of CoreServices::finalize()): every
/// read that waits for bytes stops, on every thread, from now on.
void abortReaders();
/// Undoes abortReaders(); for tests only.
void resetReadersAbortedForTest();

} // namespace crate::cache
