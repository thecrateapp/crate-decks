#include "crate/cache/progressiveregistry.h"

#include <QDir>
#include <QFileInfo>
#include <QMutexLocker>
#include <atomic>
#include <utility>

#include "crate/cache/progressivedownload.h"

namespace crate::cache {

namespace {

/// The calling thread's flag: its innermost ReaderAbortScope's.
thread_local const std::function<bool()>* tl_pIsAborted = nullptr;
/// Set by abortReaders(): the application quits.
std::atomic<bool> s_readersAborted{false};

} // namespace

ProgressiveRegistry& ProgressiveRegistry::instance() {
    static ProgressiveRegistry s_registry;
    return s_registry;
}

QString ProgressiveRegistry::keyOf(const QString& path) {
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

void ProgressiveRegistry::add(
        const QString& path, const std::shared_ptr<ProgressiveDownload>& pDownload) {
    const QString key = keyOf(path);
    const QMutexLocker locker(&m_mutex);
    if (pDownload) {
        m_downloads.insert(key, pDownload);
    } else {
        m_downloads.remove(key);
    }
}

void ProgressiveRegistry::remove(const QString& path, const ProgressiveDownload* pDownload) {
    const QString key = keyOf(path);
    const QMutexLocker locker(&m_mutex);
    const auto it = m_downloads.find(key);
    if (it == m_downloads.end()) {
        return;
    }
    if (pDownload) {
        const std::shared_ptr<ProgressiveDownload> pRegistered = it->lock();
        if (pRegistered && pRegistered.get() != pDownload) {
            return;
        }
    }
    m_downloads.erase(it);
}

std::shared_ptr<ProgressiveDownload> ProgressiveRegistry::find(const QString& path) const {
    const QString key = keyOf(path);
    const QMutexLocker locker(&m_mutex);
    return m_downloads.value(key).lock();
}

bool ProgressiveRegistry::isDownloading(const QString& path) const {
    const std::shared_ptr<ProgressiveDownload> pDownload = find(path);
    return pDownload && pDownload->state() != ProgressiveDownload::State::Complete;
}

QStringList progressiveFileTypes() {
    return {QStringLiteral("flac"), QStringLiteral("m4a"), QStringLiteral("opus")};
}

ReaderAbortScope::ReaderAbortScope(std::function<bool()> isAborted)
        : m_isAborted(std::move(isAborted)),
          m_pPrevious(tl_pIsAborted) {
    tl_pIsAborted = &m_isAborted;
}

ReaderAbortScope::~ReaderAbortScope() {
    tl_pIsAborted = m_pPrevious;
}

bool isReaderAborted() {
    if (s_readersAborted.load(std::memory_order_acquire)) {
        return true;
    }
    const std::function<bool()>* const pIsAborted = tl_pIsAborted;
    return pIsAborted && *pIsAborted && (*pIsAborted)();
}

bool hasReaderAbortScope() {
    return tl_pIsAborted != nullptr;
}

void abortReaders() {
    s_readersAborted.store(true, std::memory_order_release);
}

void resetReadersAbortedForTest() {
    s_readersAborted.store(false, std::memory_order_release);
}

} // namespace crate::cache
