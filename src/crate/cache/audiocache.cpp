#include "crate/cache/audiocache.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QTimer>
#include <QtConcurrentRun>
#include <algorithm>
#include <unordered_map>
#include <utility>

#include "crate/appidentity.h"
#include "crate/cache/cachepaths.h"
#include "crate/client/crateclient.h"
#include "util/assert.h"
#include "util/logger.h"

namespace crate::cache {

namespace {

const mixxx::Logger kLogger("crate::cache::AudioCache");

const QString kStreamPath = QStringLiteral("/api/tracks/by-entity/%1/stream");

class SystemStorageInfo : public StorageInfo {
  public:
    qint64 bytesAvailable(const QString& directory) const override {
        // The directory may not exist yet: its nearest existing parent is on
        // the same volume.
        QDir existing(directory);
        while (!existing.exists() && !existing.isRoot()) {
            if (!existing.cdUp()) {
                break;
            }
        }
        const QStorageInfo storage(existing.absolutePath());
        if (!storage.isValid() || !storage.isReady()) {
            return -1;
        }
        return storage.bytesAvailable();
    }
};

std::optional<qint64> parseLength(const QByteArray& value) {
    bool ok = false;
    const qint64 length = value.trimmed().toLongLong(&ok);
    if (!ok || length < 0) {
        return std::nullopt;
    }
    return length;
}

struct ContentRange {
    qint64 first = 0;
    /// -1 if the server does not say ("*").
    qint64 total = -1;
};

/// "bytes <first>-<last>/<total>"
std::optional<ContentRange> parseContentRange(const QByteArray& value) {
    const QByteArray trimmed = value.trimmed();
    if (!trimmed.startsWith("bytes ")) {
        return std::nullopt;
    }
    const QByteArray spec = trimmed.mid(6);
    const qsizetype dash = spec.indexOf('-');
    const qsizetype slash = spec.indexOf('/');
    if (dash <= 0 || slash <= dash) {
        return std::nullopt;
    }
    ContentRange range;
    const std::optional<qint64> first = parseLength(spec.left(dash));
    if (!first) {
        return std::nullopt;
    }
    range.first = *first;
    const QByteArray total = spec.mid(slash + 1);
    if (total != "*") {
        const std::optional<qint64> length = parseLength(total);
        if (!length) {
            return std::nullopt;
        }
        range.total = *length;
    }
    return range;
}

/// The last step of a download, on the worker.
struct Finalized {
    std::optional<Error> error;
    qint64 bytes = 0;
};

/// The size of the companion files of the track at `trackPath`.
qint64 companionBytesOf(const std::function<QStringList(const QString&)>& companionsOf,
        const QString& trackPath) {
    qint64 bytes = 0;
    const QStringList companions = companionsOf(trackPath);
    for (const QString& companion : companions) {
        const QFileInfo info(companion);
        if (info.isFile()) {
            bytes += info.size();
        }
    }
    return bytes;
}

} // namespace

/// What only the worker thread touches.
struct AudioCache::Worker {
    explicit Worker(const QString& directory)
            : index(directory) {
    }

    void closePart(quint64 downloadId) {
        const auto it = parts.find(downloadId);
        if (it != parts.end()) {
            it->second->close();
            parts.erase(it);
        }
    }

    AudioCacheIndex index;
    /// The part files being written, by download.
    std::unordered_map<quint64, std::unique_ptr<QFile>> parts;
    /// The first write error of a download.
    std::unordered_map<quint64, QString> writeErrors;
};

struct AudioCache::Download {
    enum class Phase {
        Queued,
        /// The worker looks for a part file to resume.
        Probing,
        Transferring,
        /// The worker checks the length and renames the file.
        Finalizing,
    };

    quint64 id = 0;
    QString serverId;
    QString entityUid;
    Key key;
    Priority priority = Priority::Prefetch;
    TrackHints hints;
    QList<QPointer<CacheTicket>> tickets;
    Phase phase = Phase::Queued;
    QPointer<Reply> pReply;
    int attempts = 0;
    /// Where the current request continues the part file from.
    qint64 offset = 0;
    /// Bytes the current request has received.
    qint64 received = 0;
    /// The size of the whole file; -1 if unknown.
    qint64 expected = -1;
    /// The final file, relative to the cache directory.
    QString relativePath;
    /// The file of an older revision with another extension, deleted once
    /// the new one is complete.
    QString previousPath;
    bool partOpen = false;
    /// Ignore any part file: the server's answer did not match it.
    bool restartFromZero = false;
    bool restartedFromZero = false;
    /// Counts the starts: the answer of an older start's look for a part
    /// file is ignored.
    quint64 generation = 0;
    /// A progressive download (D14) does the transfer instead.
    std::shared_ptr<ProgressiveDownload> pProgressive;
    /// The handles ensureProgressive() gave out: while any is held, the
    /// download goes on without a ticket.
    std::weak_ptr<ProgressiveDownload> handles;
    /// Paused for a progressive download that serves a deck (plan F4b,
    /// decision 4b): queued again, with its part file and its share of the
    /// free space, until a connection is free.
    bool paused = false;

    /// What its tickets ask for, or a deck while a handle is held.
    Priority currentPriority() const {
        Priority current = handles.expired() ? Priority::OfflineSet : Priority::Deck;
        for (const QPointer<CacheTicket>& pTicket : tickets) {
            if (pTicket) {
                current = std::max(current, pTicket->priority());
            }
        }
        return current;
    }
};

CacheTicket::CacheTicket(AudioCache* pCache,
        const QString& serverId,
        const QString& entityUid,
        Priority priority,
        const TrackHints& hints)
        : QObject(pCache),
          m_pCache(pCache),
          m_serverId(serverId),
          m_entityUid(entityUid),
          m_priority(priority),
          m_hints(hints) {
}

CacheTicket::~CacheTicket() {
    if (!m_finished && m_pCache) {
        m_pCache->detach(this);
    }
}

void CacheTicket::cancel() {
    if (m_finished) {
        return;
    }
    m_finished = true;
    if (m_pCache) {
        m_pCache->detach(this);
    }
    deleteLater();
}

void CacheTicket::finishReady(const QString& path) {
    if (m_finished) {
        return;
    }
    m_finished = true;
    // Posted before the signal and nothing after it: a slot may delete this.
    deleteLater();
    emit ready(path);
}

void CacheTicket::finishFailed(const Error& error) {
    if (m_finished) {
        return;
    }
    m_finished = true;
    deleteLater();
    emit failed(error);
}

const QString AudioCache::kSessionPinPrefix = QStringLiteral("session:");

QString AudioCache::defaultDirectory() {
    return QDir(dataLocation(QStandardPaths::CacheLocation))
            .filePath(QStringLiteral("crate-audio"));
}

template<typename Result, typename Task, typename Done>
void AudioCache::inWorker(Task&& task, Done&& done) {
    auto* pWatcher = new QFutureWatcher<Result>(this);
    connect(pWatcher,
            &QFutureWatcherBase::finished,
            this,
            [pWatcher, done = std::forward<Done>(done)]() mutable {
                pWatcher->deleteLater();
                done(pWatcher->result());
            });
    pWatcher->setFuture(QtConcurrent::run(&m_pool,
            [pWorker = m_pWorker, task = std::forward<Task>(task)]() mutable -> Result {
                return task(*pWorker);
            }));
}

template<typename Task>
void AudioCache::onWorker(Task&& task) {
    m_pool.start([pWorker = m_pWorker, task = std::forward<Task>(task)]() mutable {
        task(*pWorker);
    });
}

AudioCache::AudioCache(Options options, QObject* parent)
        : QObject(parent),
          m_options(std::move(options)) {
    if (m_options.directory.isEmpty()) {
        m_options.directory = defaultDirectory();
    }
    m_options.directory = QDir::cleanPath(QDir(m_options.directory).absolutePath());
    if (!m_options.pStorageInfo) {
        m_options.pStorageInfo = std::make_shared<SystemStorageInfo>();
    }
    m_options.maxDownloadsPerServer = std::max(1, m_options.maxDownloadsPerServer);
    m_options.maxAttempts = std::max(1, m_options.maxAttempts);
    m_options.limitBytes = std::max<qint64>(0, m_options.limitBytes);

    // One thread, in order, that never expires: the index's connection
    // belongs to it.
    m_pool.setMaxThreadCount(1);
    m_pool.setExpiryTimeout(-1);
    m_pWorker = std::make_shared<Worker>(m_options.directory);

    inWorker<Reconciliation>(
            [companionsOf = m_options.companionsOf,
                    directory = m_options.directory](Worker& worker) -> Reconciliation {
                if (!worker.index.open()) {
                    return Reconciliation();
                }
                Reconciliation reconciliation = worker.index.reconcile();
                if (companionsOf) {
                    for (CacheEntry& entry : reconciliation.entries) {
                        if (entry.state == CacheEntry::State::Ready) {
                            entry.companionBytes = companionBytesOf(
                                    companionsOf,
                                    QDir(directory).filePath(entry.path));
                        }
                    }
                }
                return reconciliation;
            },
            [this](const Reconciliation& reconciliation) {
                for (const CacheEntry& entry : reconciliation.entries) {
                    m_entries.insert(keyOf(entry.serverId, entry.entityUid), entry);
                }
                m_loaded = true;
                const QList<std::function<void()>> afterLoad = std::exchange(m_afterLoad, {});
                for (const auto& call : afterLoad) {
                    call();
                }
                makeRoom(0);
                const QList<QPointer<CacheTicket>> waiting = std::exchange(m_waitingForIndex, {});
                for (const QPointer<CacheTicket>& pTicket : waiting) {
                    if (pTicket && !pTicket->m_finished) {
                        resolve(pTicket);
                    }
                }
                emit loaded();
                emit usageChanged();
            });
}

AudioCache::~AudioCache() {
    // No answer reaches this object from here on; part files stay, to
    // resume at the next start.
    for (const DownloadPtr& pDownload : m_downloads) {
        dropReply(pDownload);
        closePart(pDownload);
        if (const auto& pProgressive = pDownload->pProgressive) {
            disconnect(pProgressive.get(), nullptr, this, nullptr);
            if (pDownload->phase == Download::Phase::Transferring || pDownload->paused) {
                persistProgressive(pDownload);
                const auto it = m_entries.find(pDownload->key);
                if (it != m_entries.end() && it->state == CacheEntry::State::Downloading) {
                    it->state = CacheEntry::State::Pending;
                    store(*it);
                }
                park(pDownload);
            }
            // Readers that still wait give up
            pProgressive->fail(Error::cancelled());
        }
    }
    m_downloads.clear();
    onWorker([](Worker& worker) {
        worker.parts.clear();
        worker.index.close();
    });
    m_pool.waitForDone();
}

AudioCache::Key AudioCache::keyOf(const QString& serverId, const QString& entityUid) {
    return serverId + QLatin1Char('\n') + entityUid;
}

qint64 AudioCache::now() const {
    return m_options.nowMs ? m_options.nowMs() : QDateTime::currentMSecsSinceEpoch();
}

QString AudioCache::absolutePath(const QString& relativePath) const {
    return QDir(m_options.directory).filePath(relativePath);
}

CacheEntry& AudioCache::entryOf(const QString& serverId, const QString& entityUid) {
    const Key key = keyOf(serverId, entityUid);
    auto it = m_entries.find(key);
    if (it == m_entries.end()) {
        CacheEntry entry;
        entry.serverId = serverId;
        entry.entityUid = entityUid;
        it = m_entries.insert(key, entry);
    }
    return it.value();
}

void AudioCache::store(const CacheEntry& entry) {
    onWorker([entry](Worker& worker) {
        worker.index.upsert(entry);
    });
}

CacheTicket* AudioCache::ensure(const QString& serverId,
        const QString& entityUid,
        Priority priority,
        const TrackHints& hints) {
    auto* pTicket = new CacheTicket(this, serverId, entityUid, priority, hints);
    if (!isSafePathId(serverId) || !isSafePathId(entityUid)) {
        const Error error = Error::decode(QStringLiteral("Not a track id: %1").arg(entityUid));
        QTimer::singleShot(0, pTicket, [pTicket, error] {
            pTicket->finishFailed(error);
        });
        return pTicket;
    }
    if (!m_loaded) {
        m_waitingForIndex.append(pTicket);
        return pTicket;
    }
    resolve(pTicket);
    return pTicket;
}

void AudioCache::resolve(CacheTicket* pTicket) {
    const Key key = keyOf(pTicket->serverId(), pTicket->entityUid());
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->key == key) {
            pDownload->tickets.append(pTicket);
            pDownload->priority = std::max(pDownload->priority, pTicket->priority());
            pump();
            return;
        }
    }

    const auto it = m_entries.find(key);
    if (it != m_entries.end() && it->state == CacheEntry::State::Ready) {
        const QString& wanted = pTicket->m_hints.sourceRevision;
        const bool current = wanted.isEmpty() || it->sourceRevision.isEmpty() ||
                wanted == it->sourceRevision;
        const QString path = absolutePath(it->path);
        if (current && QFileInfo::exists(path)) {
            it->lastUsedAtMs = now();
            store(*it);
            QTimer::singleShot(0, pTicket, [pTicket, path] {
                pTicket->finishReady(path);
            });
            return;
        }
        if (current) {
            kLogger.info() << "A cached file is gone; downloading it again";
        } else {
            kLogger.info() << "The track changed on the server; downloading it again";
        }
    }

    auto pDownload = std::make_shared<Download>();
    pDownload->id = m_nextDownloadId++;
    pDownload->serverId = pTicket->serverId();
    pDownload->entityUid = pTicket->entityUid();
    pDownload->key = key;
    pDownload->priority = pTicket->priority();
    pDownload->hints = pTicket->m_hints;
    pDownload->tickets.append(pTicket);
    m_downloads.push_back(pDownload);
    pump();
    emit usageChanged();
    emit trackChanged(pDownload->serverId, pDownload->entityUid);
}

void AudioCache::detach(CacheTicket* pTicket) {
    const auto isTicket = [pTicket](const QPointer<CacheTicket>& pOther) {
        return pOther.isNull() || pOther.data() == pTicket;
    };
    m_waitingForIndex.removeIf(isTicket);
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->tickets.removeIf(isTicket) == 0) {
            continue;
        }
        if (!pDownload->tickets.isEmpty() || !pDownload->handles.expired()) {
            pDownload->priority = pDownload->currentPriority();
            return;
        }
        if (pDownload->phase != Download::Phase::Finalizing) {
            // Copied: stop() removes it from m_downloads.
            const DownloadPtr pStopped = pDownload;
            stop(pStopped);
        }
        return;
    }
}

int AudioCache::connectionsOf(const QString& serverId) const {
    int connections = 0;
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->serverId != serverId ||
                (pDownload->phase != Download::Phase::Probing &&
                        pDownload->phase != Download::Phase::Transferring)) {
            continue;
        }
        connections += pDownload->pProgressive ? pDownload->pProgressive->connectionLimit() : 1;
    }
    return connections;
}

bool AudioCache::isListed(const DownloadPtr& pDownload) const {
    return std::find(m_downloads.cbegin(), m_downloads.cend(), pDownload) != m_downloads.cend();
}

bool AudioCache::grantConnection(const DownloadPtr& pDownload) const {
    if (!isListed(pDownload) ||
            connectionsOf(pDownload->serverId) >= m_options.maxDownloadsPerServer) {
        return false;
    }
    // A download waiting for its first connection comes before a second
    // one: one of Auto DJ or a deck always, any other unless this download
    // serves a deck
    const Priority outranking = std::min(pDownload->priority, Priority::AutoDj);
    return std::none_of(m_downloads.cbegin(),
            m_downloads.cend(),
            [&pDownload, outranking](const DownloadPtr& pOther) {
                return pOther != pDownload && pOther->serverId == pDownload->serverId &&
                        pOther->phase == Download::Phase::Queued &&
                        pOther->priority >= outranking;
            });
}

bool AudioCache::reclaimConnection(const QString& serverId) {
    DownloadPtr pLowest;
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->serverId == serverId && pDownload->pProgressive &&
                pDownload->phase == Download::Phase::Transferring &&
                pDownload->pProgressive->connectionLimit() > 1 &&
                (!pLowest || pDownload->priority < pLowest->priority)) {
            pLowest = pDownload;
        }
    }
    if (!pLowest) {
        return false;
    }
    ProgressiveDownload* const pProgressive = pLowest->pProgressive.get();
    pProgressive->setConnectionLimit(pProgressive->connectionLimit() - 1);
    return true;
}

bool AudioCache::pauseBackgroundDownload(const QString& serverId) {
    DownloadPtr pLowest;
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->serverId != serverId || pDownload->priority > Priority::Prefetch ||
                (pDownload->phase != Download::Phase::Probing &&
                        pDownload->phase != Download::Phase::Transferring)) {
            continue;
        }
        // The lowest first; of two alike, the one that came last
        if (!pLowest || pDownload->priority <= pLowest->priority) {
            pLowest = pDownload;
        }
    }
    if (!pLowest) {
        return false;
    }
    kLogger.info() << "Pausing the download of" << pLowest->entityUid << "for a deck";
    const bool transferring = pLowest->phase == Download::Phase::Transferring;
    // Queued first: what the pause sends finds it waiting
    pLowest->phase = Download::Phase::Queued;
    pLowest->paused = true;
    if (pLowest->pProgressive) {
        // Its ranges are kept as it pauses
        pLowest->pProgressive->pause();
    } else {
        dropReply(pLowest);
        closePart(pLowest);
        if (transferring) {
            // The request it stopped was no failed attempt
            pLowest->attempts = std::max(0, pLowest->attempts - 1);
        }
    }
    const auto it = m_entries.find(pLowest->key);
    if (it != m_entries.end() && it->state == CacheEntry::State::Downloading) {
        it->state = CacheEntry::State::Pending;
        store(*it);
    }
    emit usageChanged();
    emit trackChanged(pLowest->serverId, pLowest->entityUid);
    return true;
}

void AudioCache::offerConnections(const QString& serverId) {
    std::vector<DownloadPtr> progressive;
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->serverId == serverId && pDownload->pProgressive &&
                pDownload->phase == Download::Phase::Transferring) {
            progressive.push_back(pDownload);
        }
    }
    std::stable_sort(progressive.begin(),
            progressive.end(),
            [](const DownloadPtr& a, const DownloadPtr& b) {
                return a->priority > b->priority;
            });
    for (const DownloadPtr& pDownload : progressive) {
        if (connectionsOf(serverId) >= m_options.maxDownloadsPerServer) {
            return;
        }
        if (isListed(pDownload)) {
            pDownload->pProgressive->offerConnection();
        }
    }
}

void AudioCache::pump() {
    if (!m_loaded) {
        return;
    }
    QStringList servers;
    for (const DownloadPtr& pDownload : m_downloads) {
        if (!servers.contains(pDownload->serverId)) {
            servers.append(pDownload->serverId);
        }
    }
    for (const QString& serverId : std::as_const(servers)) {
        pumpServer(serverId);
    }
}

void AudioCache::pumpServer(const QString& serverId) {
    std::vector<DownloadPtr> queued;
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->serverId == serverId && pDownload->phase == Download::Phase::Queued) {
            queued.push_back(pDownload);
        }
    }
    // The most urgent first, then in order of arrival.
    std::stable_sort(queued.begin(), queued.end(), [](const DownloadPtr& a, const DownloadPtr& b) {
        return a->priority > b->priority;
    });
    const int maxConnections = m_options.maxDownloadsPerServer;
    // A start may end another download at once, and pump() again
    const auto mayStart = [this](const DownloadPtr& pDownload) {
        return pDownload->phase == Download::Phase::Queued && isListed(pDownload);
    };
    // Auto DJ and the decks first: a second connection of a progressive
    // download goes back for them
    for (const DownloadPtr& pDownload : queued) {
        if (pDownload->priority < Priority::AutoDj || !mayStart(pDownload)) {
            continue;
        }
        if (connectionsOf(serverId) >= maxConnections) {
            reclaimConnection(serverId);
        }
        // Only a progressive download, which serves a deck, pauses others
        if (connectionsOf(serverId) >= maxConnections && pDownload->pProgressive &&
                pDownload->priority == Priority::Deck) {
            pauseBackgroundDownload(serverId);
        }
        if (connectionsOf(serverId) < maxConnections) {
            start(pDownload);
        }
    }
    // Then the second connections of the progressive downloads that serve a
    // deck, and the rest
    offerConnections(serverId);
    for (const DownloadPtr& pDownload : queued) {
        if (mayStart(pDownload) && connectionsOf(serverId) < maxConnections) {
            start(pDownload);
        }
    }
    offerConnections(serverId);
}

void AudioCache::schedulePump() {
    if (m_pumpScheduled) {
        return;
    }
    m_pumpScheduled = true;
    QTimer::singleShot(0, this, [this] {
        m_pumpScheduled = false;
        pump();
    });
}

void AudioCache::start(const DownloadPtr& pDownload) {
    pDownload->paused = false;
    if (pDownload->pProgressive &&
            pDownload->pProgressive->state() == ProgressiveDownload::State::Paused) {
        // Paused for a deck: it goes on with what it has
        pDownload->phase = Download::Phase::Transferring;
        CacheEntry& entry = entryOf(pDownload->serverId, pDownload->entityUid);
        entry.state = CacheEntry::State::Downloading;
        store(entry);
        pDownload->pProgressive->start();
        emit usageChanged();
        emit trackChanged(pDownload->serverId, pDownload->entityUid);
        return;
    }
    if (!pDownload->pProgressive) {
        // The part file of a progressive download has its parts anywhere:
        // only a progressive download resumes it
        const auto entry = m_entries.constFind(pDownload->key);
        if (entry != m_entries.cend() && !entry->ranges.isEmpty() && !entry->path.isEmpty() &&
                entry->state != CacheEntry::State::Ready) {
            makeProgressive(pDownload, entry->path);
        }
    }
    if (pDownload->pProgressive) {
        startProgressive(pDownload);
        return;
    }
    pDownload->phase = Download::Phase::Probing;
    const quint64 generation = ++pDownload->generation;
    QString partPath;
    bool discard = pDownload->restartFromZero;
    const auto it = m_entries.constFind(pDownload->key);
    if (it != m_entries.cend() && !it->path.isEmpty() && it->state != CacheEntry::State::Ready) {
        partPath = absolutePath(partPathOf(it->path));
        const QString& wanted = pDownload->hints.sourceRevision;
        const bool revisionChanged = !wanted.isEmpty() && !it->sourceRevision.isEmpty() &&
                wanted != it->sourceRevision;
        // Without its ETag a part file cannot be resumed safely.
        discard = discard || it->etag.isEmpty() || revisionChanged;
    }
    const std::weak_ptr<Download> weakDownload = pDownload;
    inWorker<qint64>(
            [partPath, discard](Worker&) -> qint64 {
                if (partPath.isEmpty() || !QFileInfo(partPath).isFile()) {
                    return 0;
                }
                if (discard) {
                    QFile::remove(partPath);
                    return 0;
                }
                return QFileInfo(partPath).size();
            },
            [this, weakDownload, generation](qint64 offset) {
                const DownloadPtr pDownload = weakDownload.lock();
                if (pDownload && pDownload->phase == Download::Phase::Probing &&
                        pDownload->generation == generation && !pDownload->pProgressive) {
                    request(pDownload, offset);
                }
            });
}

void AudioCache::makeProgressive(const DownloadPtr& pDownload, const QString& relativePath) {
    pDownload->relativePath = relativePath;
    ProgressiveDownload::Options options;
    options.path = absolutePath(relativePath);
    options.streamPath = kStreamPath.arg(pDownload->entityUid);
    options.client = [this, serverId = pDownload->serverId]() -> Client* {
        return m_options.clientFor ? m_options.clientFor(serverId) : nullptr;
    };
    options.byteLength = pDownload->hints.byteLength.value_or(-1);
    options.headBytes = m_options.progressiveHeadBytes;
    options.tailBytes = m_options.progressiveTailBytes;
    options.nearBytes = m_options.progressiveNearBytes;
    const std::weak_ptr<Download> weakDownload = pDownload;
    // The handles may outlive the cache
    options.acquireConnection = [pCache = QPointer<AudioCache>(this), weakDownload] {
        const DownloadPtr pActive = weakDownload.lock();
        return pCache && pActive && pCache->grantConnection(pActive);
    };
    // Without a parent: the handles may outlive the cache. It goes on the
    // main thread, whichever thread drops it last
    pDownload->pProgressive = std::shared_ptr<ProgressiveDownload>(
            new ProgressiveDownload(options), [](ProgressiveDownload* pProgressive) {
                pProgressive->deleteLater();
            });
    ProgressiveDownload* const pProgressive = pDownload->pProgressive.get();
    const auto active = [this, weakDownload]() -> DownloadPtr {
        DownloadPtr pActive = weakDownload.lock();
        if (!pActive ||
                std::find(m_downloads.cbegin(), m_downloads.cend(), pActive) ==
                        m_downloads.cend()) {
            return nullptr;
        }
        return pActive;
    };
    connect(pProgressive, &ProgressiveDownload::sizeKnown, this, [this, active](qint64 size) {
        if (const DownloadPtr pActive = active()) {
            onProgressiveSize(pActive, size);
        }
    });
    connect(pProgressive,
            &ProgressiveDownload::progress,
            this,
            [this, active](qint64 bytesDownloaded, qint64 byteLength) {
                const DownloadPtr pActive = active();
                if (!pActive) {
                    return;
                }
                pActive->offset = 0;
                pActive->received = bytesDownloaded;
                pActive->expected = byteLength;
                const QList<QPointer<CacheTicket>> tickets = pActive->tickets;
                for (const QPointer<CacheTicket>& pTicket : tickets) {
                    if (pTicket) {
                        emit pTicket->progress(bytesDownloaded, byteLength);
                    }
                }
                emit trackChanged(pActive->serverId, pActive->entityUid);
            });
    connect(pProgressive, &ProgressiveDownload::rangesChanged, this, [this, active] {
        if (const DownloadPtr pActive = active()) {
            persistProgressive(pActive);
        }
    });
    connect(pProgressive, &ProgressiveDownload::completed, this, [this, active] {
        if (const DownloadPtr pActive = active()) {
            onProgressiveCompleted(pActive);
        }
    });
    connect(pProgressive,
            &ProgressiveDownload::failed,
            this,
            [this, active](const Error& error) {
                if (const DownloadPtr pActive = active()) {
                    park(pActive);
                    finish(pActive, error);
                }
            });
    // Out of the call that released it: a start may call back into it
    connect(pProgressive, &ProgressiveDownload::connectionReleased, this, [this] {
        schedulePump();
    });
    connect(pProgressive, &ProgressiveDownload::unused, this, [this, active] {
        const DownloadPtr pActive = active();
        if (!pActive || !pActive->handles.expired() ||
                pActive->phase == Download::Phase::Finalizing) {
            return;
        }
        if (pActive->tickets.isEmpty()) {
            stop(pActive);
            return;
        }
        // No deck holds it any more: its tickets say how urgent it is, and
        // one of an offline set or the prefetch gives way to a deck (4b)
        pActive->priority = pActive->currentPriority();
    });
}

std::shared_ptr<ProgressiveDownload> AudioCache::handleOf(const DownloadPtr& pDownload) {
    if (std::shared_ptr<ProgressiveDownload> pHandle = pDownload->handles.lock()) {
        return pHandle;
    }
    /// Shares the download while any handle is held, and tells it when the
    /// last one goes, from whichever thread that is.
    struct Holder {
        std::shared_ptr<ProgressiveDownload> pProgressive;
        ~Holder() {
            if (ProgressiveDownload* const pRaw = pProgressive.get()) {
                QMetaObject::invokeMethod(
                        pRaw, [pRaw] { emit pRaw->unused(); }, Qt::QueuedConnection);
            }
        }
    };
    auto pHolder = std::make_shared<Holder>();
    pHolder->pProgressive = pDownload->pProgressive;
    std::shared_ptr<ProgressiveDownload> pHandle(pHolder, pHolder->pProgressive.get());
    pDownload->handles = pHandle;
    return pHandle;
}

std::shared_ptr<ProgressiveDownload> AudioCache::ensureProgressive(
        const QString& serverId, const QString& entityUid, const TrackHints& hints) {
    if (!m_loaded || !isSafePathId(serverId) || !isSafePathId(entityUid)) {
        return nullptr;
    }
    const Key key = keyOf(serverId, entityUid);
    const auto entry = m_entries.constFind(key);
    // The file it writes: the one the index names, else by the format
    QString relativePath;
    if (entry != m_entries.cend() && !entry->path.isEmpty()) {
        relativePath = entry->path;
    } else {
        const QString extension = extensionFor(hints.format, QByteArray());
        if (!extension.isEmpty()) {
            relativePath = relativeAudioPath(serverId, entityUid, extension);
        }
    }
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->key != key) {
            continue;
        }
        if (pDownload->pProgressive) {
            pDownload->priority = Priority::Deck;
            std::shared_ptr<ProgressiveDownload> pHandle = handleOf(pDownload);
            if (pDownload->phase == Download::Phase::Queued) {
                // Now for a deck: it may pause a download of lower priority
                pump();
            }
            return pHandle;
        }
        if (pDownload->phase == Download::Phase::Finalizing || relativePath.isEmpty()) {
            return nullptr;
        }
        // The download under way becomes progressive, with what it has
        if (pDownload->hints.byteLength.value_or(-1) < 0) {
            pDownload->hints.byteLength = hints.byteLength;
        }
        pDownload->priority = Priority::Deck;
        const bool underWay = pDownload->phase != Download::Phase::Queued;
        dropReply(pDownload);
        closePart(pDownload);
        pDownload->offset = 0;
        pDownload->received = 0;
        makeProgressive(pDownload, relativePath);
        std::shared_ptr<ProgressiveDownload> pHandle = handleOf(pDownload);
        if (underWay) {
            start(pDownload);
        } else {
            pump();
        }
        return pHandle;
    }
    if (entry != m_entries.cend() && entry->state == CacheEntry::State::Ready) {
        const QString& wanted = hints.sourceRevision;
        const bool current = wanted.isEmpty() || entry->sourceRevision.isEmpty() ||
                wanted == entry->sourceRevision;
        if (current && QFileInfo::exists(absolutePath(entry->path))) {
            return nullptr;
        }
    }
    if (relativePath.isEmpty()) {
        return nullptr;
    }
    auto pDownload = std::make_shared<Download>();
    pDownload->id = m_nextDownloadId++;
    pDownload->serverId = serverId;
    pDownload->entityUid = entityUid;
    pDownload->key = key;
    pDownload->priority = Priority::Deck;
    pDownload->hints = hints;
    makeProgressive(pDownload, relativePath);
    std::shared_ptr<ProgressiveDownload> pHandle = handleOf(pDownload);
    m_downloads.push_back(pDownload);
    pump();
    emit usageChanged();
    emit trackChanged(serverId, entityUid);
    return pHandle;
}

void AudioCache::startProgressive(const DownloadPtr& pDownload) {
    pDownload->phase = Download::Phase::Probing;
    const quint64 generation = ++pDownload->generation;
    const QString path = absolutePath(pDownload->relativePath);
    const QString partPath = partPathOf(path);
    CacheEntry stored;
    if (const auto it = m_entries.constFind(pDownload->key); it != m_entries.cend()) {
        stored = it.value();
    }
    const QString& wanted = pDownload->hints.sourceRevision;
    const bool revisionChanged = !wanted.isEmpty() &&
            !stored.sourceRevision.isEmpty() && wanted != stored.sourceRevision;
    // A complete file of another revision, or parts without the ETag they
    // came with, are never resumed
    const bool discard = pDownload->restartFromZero || stored.etag.isEmpty() || revisionChanged ||
            stored.state == CacheEntry::State::Ready;
    const QString ranges = stored.ranges;
    const std::weak_ptr<Download> weakDownload = pDownload;
    inWorker<std::optional<RangeMap>>(
            [path, partPath, discard, ranges](Worker&) -> std::optional<RangeMap> {
                if (discard) {
                    QFile::remove(partPath);
                    return std::nullopt;
                }
                std::optional<RangeMap> parsed = RangeMap::fromString(ranges);
                if (QFileInfo(partPath).isFile()) {
                    RangeMap map;
                    if (parsed && !parsed->isEmpty()) {
                        map = *parsed;
                    } else {
                        // The part file of a full download: its bytes from
                        // the start
                        map.add(0, QFileInfo(partPath).size());
                    }
                    // Back at its final path, where it is read
                    QFile::remove(path);
                    if (!QFile::rename(partPath, path)) {
                        QFile::remove(partPath);
                        return std::nullopt;
                    }
                    return map;
                }
                if (parsed && !parsed->isEmpty() && QFileInfo(path).isFile()) {
                    return parsed;
                }
                return std::nullopt;
            },
            [this, weakDownload, generation, stored](const std::optional<RangeMap>& ranges) {
                const DownloadPtr pDownload = weakDownload.lock();
                if (!pDownload || pDownload->generation != generation ||
                        pDownload->phase != Download::Phase::Probing) {
                    return;
                }
                ProgressiveDownload::Resume resume;
                CacheEntry& entry = entryOf(pDownload->serverId, pDownload->entityUid);
                if (ranges) {
                    resume.etag = stored.etag;
                    resume.byteLength = stored.bytes > 0 ? stored.bytes : -1;
                    resume.ranges = *ranges;
                } else {
                    entry.etag.clear();
                    entry.ranges.clear();
                    entry.sourceRevision = pDownload->hints.sourceRevision;
                }
                if (!entry.path.isEmpty() && entry.path != pDownload->relativePath) {
                    pDownload->previousPath = entry.path;
                }
                entry.path = pDownload->relativePath;
                // Not Ready from here on, so that it is never evicted
                entry.state = CacheEntry::State::Downloading;
                entry.lastUsedAtMs = now();
                store(entry);
                pDownload->phase = Download::Phase::Transferring;
                pDownload->restartFromZero = false;
                ++pDownload->attempts;
                pDownload->pProgressive->start(resume);
                emit usageChanged();
                emit trackChanged(pDownload->serverId, pDownload->entityUid);
            });
}

void AudioCache::onProgressiveSize(const DownloadPtr& pDownload, qint64 byteLength) {
    pDownload->expected = byteLength;
    CacheEntry& entry = entryOf(pDownload->serverId, pDownload->entityUid);
    entry.bytes = byteLength;
    store(entry);
    // What it still has to write must fit, like any download
    const qint64 missing =
            byteLength - pDownload->pProgressive->downloadedRanges().coveredBytes();
    if (!makeRoom(std::max<qint64>(0, missing), pDownload.get())) {
        pDownload->pProgressive->fail(Error::storage(
                QStringLiteral("Not enough free space for the track on the cache's disk")));
    }
}

void AudioCache::onProgressiveCompleted(const DownloadPtr& pDownload) {
    pDownload->phase = Download::Phase::Finalizing;
    const ProgressiveDownload::Resume resume = pDownload->pProgressive->resumeState();
    CacheEntry& entry = entryOf(pDownload->serverId, pDownload->entityUid);
    entry.state = CacheEntry::State::Ready;
    entry.path = pDownload->relativePath;
    entry.bytes = resume.byteLength;
    entry.etag = resume.etag;
    entry.ranges.clear();
    entry.companionBytes = m_options.companionsOf
            ? companionBytesOf(m_options.companionsOf, absolutePath(entry.path))
            : 0;
    entry.lastUsedAtMs = now();
    store(entry);
    const QString previousPath = pDownload->previousPath.isEmpty() ||
                    pDownload->previousPath == pDownload->relativePath
            ? QString()
            : absolutePath(pDownload->previousPath);
    if (!previousPath.isEmpty()) {
        onWorker([previousPath](Worker&) { QFile::remove(previousPath); });
    }
    finish(pDownload, std::nullopt);
}

void AudioCache::persistProgressive(const DownloadPtr& pDownload) {
    const ProgressiveDownload::Resume resume = pDownload->pProgressive->resumeState();
    CacheEntry& entry = entryOf(pDownload->serverId, pDownload->entityUid);
    if (entry.state == CacheEntry::State::Ready) {
        return;
    }
    entry.etag = resume.etag;
    entry.ranges = resume.ranges.toString();
    if (resume.byteLength >= 0) {
        entry.bytes = resume.byteLength;
    }
    store(entry);
}

void AudioCache::park(const DownloadPtr& pDownload) {
    if (pDownload->relativePath.isEmpty()) {
        return;
    }
    const auto it = m_entries.constFind(pDownload->key);
    if (it != m_entries.cend() && it->state == CacheEntry::State::Ready) {
        return;
    }
    const bool worthKeeping = it != m_entries.cend() && !it->ranges.isEmpty() &&
            !it->etag.isEmpty();
    const QString path = absolutePath(pDownload->relativePath);
    // Where an open file cannot be renamed, it stays where it is, and the
    // next start parks it (AudioCacheIndex::reconcile())
    onWorker([path, worthKeeping](Worker&) {
        const QString partPath = partPathOf(path);
        if (!worthKeeping) {
            QFile::remove(path);
            QFile::remove(partPath);
            return;
        }
        QFile::remove(partPath);
        if (!QFile::rename(path, partPath)) {
            kLogger.warning() << "Cannot move the incomplete" << path << "to its part file";
        }
    });
}

void AudioCache::request(const DownloadPtr& pDownload, qint64 offset) {
    Client* const pClient =
            m_options.clientFor ? m_options.clientFor(pDownload->serverId) : nullptr;
    if (!pClient) {
        finish(pDownload, Error::network(QStringLiteral("The Crate server is not available")));
        return;
    }
    RequestOptions options;
    options.streamBody = true;
    const auto it = m_entries.constFind(pDownload->key);
    if (offset > 0 && it != m_entries.cend()) {
        options.headers = {
                {QByteArrayLiteral("Range"),
                        QByteArrayLiteral("bytes=") + QByteArray::number(offset) + '-'},
                {QByteArrayLiteral("If-Range"), it->etag.toUtf8()},
        };
    } else {
        offset = 0;
    }
    pDownload->phase = Download::Phase::Transferring;
    pDownload->offset = offset;
    pDownload->received = 0;
    pDownload->restartFromZero = false;
    ++pDownload->attempts;

    Reply* const pReply = pClient->get(kStreamPath.arg(pDownload->entityUid), options);
    pDownload->pReply = pReply;
    const std::weak_ptr<Download> weakDownload = pDownload;
    connect(pReply, &Reply::headersReceived, this, [this, weakDownload, pReply] {
        if (const DownloadPtr pActive = weakDownload.lock()) {
            onHeaders(pActive, pReply);
        }
    });
    connect(pReply, &Reply::bodyReceived, this, [this, weakDownload](const QByteArray& chunk) {
        if (const DownloadPtr pActive = weakDownload.lock()) {
            onBody(pActive, chunk);
        }
    });
    connect(pReply, &Reply::finished, this, [this, weakDownload](const JsonResult& result) {
        if (const DownloadPtr pActive = weakDownload.lock()) {
            onFinished(pActive, result);
        }
    });
    // A Client that goes away deletes its Replies without an answer.
    connect(pReply, &QObject::destroyed, this, [this, weakDownload] {
        if (const DownloadPtr pActive = weakDownload.lock()) {
            pActive->pReply = nullptr;
            finish(pActive, Error::network(QStringLiteral("The Crate server is gone")));
        }
    });
}

void AudioCache::onHeaders(const DownloadPtr& pDownload, Reply* pReply) {
    const int status = pReply->httpStatus();
    qint64 offset = 0;
    qint64 expected = -1;
    if (status == 206) {
        const std::optional<ContentRange> range =
                parseContentRange(pReply->rawHeader(QByteArrayLiteral("Content-Range")));
        if (!range || range->first != pDownload->offset) {
            kLogger.warning() << "The server resumed a download at another offset";
            dropReply(pDownload);
            closePart(pDownload);
            if (pDownload->restartedFromZero) {
                finish(pDownload, Error::decode(QStringLiteral("The server sent another range")));
                return;
            }
            pDownload->restartedFromZero = true;
            pDownload->restartFromZero = true;
            start(pDownload);
            return;
        }
        offset = range->first;
        expected = range->total;
    } else {
        // The whole file, also when If-Range did not match: it changed.
        if (const std::optional<qint64> length =
                        parseLength(pReply->rawHeader(QByteArrayLiteral("Content-Length")))) {
            expected = *length;
        }
    }
    if (expected < 0 && pDownload->hints.byteLength) {
        expected = *pDownload->hints.byteLength;
    }
    pDownload->offset = offset;
    pDownload->expected = expected;

    CacheEntry& entry = entryOf(pDownload->serverId, pDownload->entityUid);
    QString relativePath = entry.path;
    if (relativePath.isEmpty() || offset == 0) {
        const QString extension = extensionFor(
                pDownload->hints.format, pReply->rawHeader(QByteArrayLiteral("Content-Type")));
        if (extension.isEmpty()) {
            dropReply(pDownload);
            finish(pDownload, Error::decode(QStringLiteral("The track's audio format is unknown")));
            return;
        }
        relativePath = relativeAudioPath(pDownload->serverId, pDownload->entityUid, extension);
    }
    if (!entry.path.isEmpty() && entry.path != relativePath) {
        pDownload->previousPath = entry.path;
    }
    pDownload->relativePath = relativePath;
    // Not Ready from here on, so that it is never evicted to make room for
    // itself.
    entry.state = CacheEntry::State::Downloading;

    if (!makeRoom(expected > 0 ? expected - offset : 0, pDownload.get())) {
        dropReply(pDownload);
        finish(pDownload,
                Error::storage(QStringLiteral(
                        "Not enough free space for the track on the cache's disk")));
        return;
    }
    CacheEntry& stored = entryOf(pDownload->serverId, pDownload->entityUid);
    stored.path = relativePath;
    stored.bytes = std::max<qint64>(0, expected);
    stored.etag = QString::fromLatin1(pReply->rawHeader(QByteArrayLiteral("ETag")));
    if (offset == 0) {
        stored.sourceRevision = pDownload->hints.sourceRevision;
    }
    stored.lastUsedAtMs = now();
    store(stored);

    const quint64 id = pDownload->id;
    const QString partPath = absolutePath(partPathOf(relativePath));
    const bool truncate = offset == 0;
    pDownload->partOpen = true;
    onWorker([id, partPath, truncate](Worker& worker) {
        worker.closePart(id);
        worker.writeErrors.erase(id);
        QDir().mkpath(QFileInfo(partPath).absolutePath());
        auto pFile = std::make_unique<QFile>(partPath);
        const QIODevice::OpenMode mode = QIODevice::WriteOnly |
                (truncate ? QIODevice::Truncate : QIODevice::Append);
        if (!pFile->open(mode)) {
            worker.writeErrors.emplace(id, pFile->errorString());
            return;
        }
        worker.parts.emplace(id, std::move(pFile));
    });
    emit usageChanged();
    emit trackChanged(pDownload->serverId, pDownload->entityUid);
}

void AudioCache::onBody(const DownloadPtr& pDownload, const QByteArray& chunk) {
    if (!pDownload->partOpen) {
        return;
    }
    pDownload->received += chunk.size();
    const quint64 id = pDownload->id;
    onWorker([this, id, chunk](Worker& worker) {
        const auto it = worker.parts.find(id);
        if (it == worker.parts.end()) {
            return;
        }
        QFile* const pFile = it->second.get();
        if (pFile->write(chunk) == chunk.size() && pFile->flush()) {
            return;
        }
        worker.writeErrors.emplace(id, pFile->errorString());
        worker.closePart(id);
        // The destructor waits for this thread, so this object is alive.
        QMetaObject::invokeMethod(
                this, [this, id] { onWriteFailed(id); }, Qt::QueuedConnection);
    });
    const qint64 bytesReceived = pDownload->offset + pDownload->received;
    const QList<QPointer<CacheTicket>> tickets = pDownload->tickets;
    for (const QPointer<CacheTicket>& pTicket : tickets) {
        if (pTicket) {
            emit pTicket->progress(bytesReceived, pDownload->expected);
        }
    }
    emit trackChanged(pDownload->serverId, pDownload->entityUid);
}

void AudioCache::onWriteFailed(quint64 downloadId) {
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->id == downloadId && pDownload->phase == Download::Phase::Transferring) {
            const DownloadPtr pFailed = pDownload;
            dropReply(pFailed);
            // It reports the write error.
            finalize(pFailed);
            return;
        }
    }
}

void AudioCache::onFinished(const DownloadPtr& pDownload, const JsonResult& result) {
    if (Reply* const pReply = pDownload->pReply) {
        disconnect(pReply, nullptr, this, nullptr);
    }
    pDownload->pReply = nullptr;
    if (result.ok()) {
        finalize(pDownload);
        return;
    }
    closePart(pDownload);
    const Error& error = result.error();
    if (error.kind == Error::Kind::Http && error.httpStatus == 416 &&
            !pDownload->restartedFromZero) {
        // The part file is not a prefix of the server's file.
        pDownload->restartedFromZero = true;
        pDownload->restartFromZero = true;
        start(pDownload);
        return;
    }
    if (error.kind == Error::Kind::Network && pDownload->received > 0 &&
            pDownload->attempts < m_options.maxAttempts) {
        kLogger.info() << "A download broke off; resuming it";
        start(pDownload);
        return;
    }
    finish(pDownload, error);
}

void AudioCache::finalize(const DownloadPtr& pDownload) {
    pDownload->phase = Download::Phase::Finalizing;
    pDownload->partOpen = false;
    if (pDownload->relativePath.isEmpty()) {
        finish(pDownload, Error::decode(QStringLiteral("The server sent no audio")));
        return;
    }
    const quint64 id = pDownload->id;
    const QString path = absolutePath(pDownload->relativePath);
    const QString partPath = partPathOf(path);
    const QString previousPath =
            pDownload->previousPath.isEmpty() ? QString() : absolutePath(pDownload->previousPath);
    const qint64 expected = pDownload->expected;
    const std::weak_ptr<Download> weakDownload = pDownload;
    inWorker<Finalized>(
            [id, path, partPath, previousPath, expected](Worker& worker) -> Finalized {
                worker.closePart(id);
                Finalized finalized;
                const auto writeError = worker.writeErrors.find(id);
                if (writeError != worker.writeErrors.end()) {
                    finalized.error = Error::storage(
                            QStringLiteral("Cannot write the track: %1").arg(writeError->second));
                    worker.writeErrors.erase(writeError);
                    QFile::remove(partPath);
                    return finalized;
                }
                const qint64 size = QFileInfo(partPath).size();
                if (expected >= 0 && size != expected) {
                    QFile::remove(partPath);
                    finalized.error = Error::decode(
                            QStringLiteral("The download has %1 bytes instead of %2")
                                    .arg(size)
                                    .arg(expected));
                    return finalized;
                }
                // An older file of the track (another revision) gives way.
                if (QFileInfo::exists(path)) {
                    QFile::remove(path);
                }
                if (!QFile::rename(partPath, path)) {
                    finalized.error = Error::storage(QStringLiteral("Cannot rename %1").arg(path));
                    return finalized;
                }
                if (!previousPath.isEmpty() && previousPath != path) {
                    QFile::remove(previousPath);
                }
                finalized.bytes = size;
                return finalized;
            },
            [this, weakDownload](const Finalized& finalized) {
                const DownloadPtr pDownload = weakDownload.lock();
                if (!pDownload) {
                    return;
                }
                if (finalized.error) {
                    finish(pDownload, finalized.error);
                    return;
                }
                CacheEntry& entry = entryOf(pDownload->serverId, pDownload->entityUid);
                entry.state = CacheEntry::State::Ready;
                entry.path = pDownload->relativePath;
                entry.bytes = finalized.bytes;
                // A new file of the track: what was made from the old one
                // is measured again
                entry.companionBytes = m_options.companionsOf
                        ? companionBytesOf(m_options.companionsOf, absolutePath(entry.path))
                        : 0;
                entry.lastUsedAtMs = now();
                store(entry);
                finish(pDownload, std::nullopt);
            });
}

void AudioCache::finish(const DownloadPtr& pDownload, const std::optional<Error>& error) {
    dropReply(pDownload);
    closePart(pDownload);
    QString path;
    const auto it = m_entries.find(pDownload->key);
    if (error) {
        kLogger.warning() << "The download of" << pDownload->entityUid
                          << "failed:" << error->message;
        if (it != m_entries.end() && it->state != CacheEntry::State::Ready) {
            it->state = CacheEntry::State::Failed;
            store(*it);
        }
    } else if (it != m_entries.end()) {
        path = absolutePath(it->path);
    }
    const QList<QPointer<CacheTicket>> tickets = pDownload->tickets;
    forget(pDownload);
    for (const QPointer<CacheTicket>& pTicket : tickets) {
        if (!pTicket) {
            continue;
        }
        if (error) {
            pTicket->finishFailed(*error);
        } else {
            pTicket->finishReady(path);
        }
    }
    pump();
    emit usageChanged();
    emit trackChanged(pDownload->serverId, pDownload->entityUid);
}

void AudioCache::stop(const DownloadPtr& pDownload) {
    dropReply(pDownload);
    closePart(pDownload);
    // A download paused for a deck has its file where it is read too
    const bool transferring =
            pDownload->phase == Download::Phase::Transferring || pDownload->paused;
    if (const auto& pProgressive = pDownload->pProgressive) {
        disconnect(pProgressive.get(), nullptr, this, nullptr);
        if (transferring) {
            pProgressive->pause();
            persistProgressive(pDownload);
        }
    }
    const auto it = m_entries.find(pDownload->key);
    if (it != m_entries.end() && it->state == CacheEntry::State::Downloading) {
        it->state = CacheEntry::State::Pending;
        store(*it);
    }
    if (pDownload->pProgressive && transferring) {
        park(pDownload);
    }
    const QString serverId = pDownload->serverId;
    const QString entityUid = pDownload->entityUid;
    forget(pDownload);
    pump();
    emit usageChanged();
    emit trackChanged(serverId, entityUid);
}

void AudioCache::dropReply(const DownloadPtr& pDownload) {
    Reply* const pReply = pDownload->pReply;
    pDownload->pReply = nullptr;
    if (pReply) {
        disconnect(pReply, nullptr, this, nullptr);
        pReply->cancel();
    }
}

void AudioCache::closePart(const DownloadPtr& pDownload) {
    if (!pDownload->partOpen) {
        return;
    }
    pDownload->partOpen = false;
    const quint64 id = pDownload->id;
    onWorker([id](Worker& worker) {
        worker.closePart(id);
        worker.writeErrors.erase(id);
    });
}

void AudioCache::forget(const DownloadPtr& pDownload) {
    // Keep it alive while it is removed.
    const DownloadPtr pKept = pDownload;
    m_downloads.erase(std::remove(m_downloads.begin(), m_downloads.end(), pKept),
            m_downloads.end());
}

std::optional<QString> AudioCache::cachedPath(
        const QString& serverId, const QString& entityUid) const {
    const auto it = m_entries.constFind(keyOf(serverId, entityUid));
    if (it == m_entries.cend() || it->state != CacheEntry::State::Ready) {
        return std::nullopt;
    }
    return absolutePath(it->path);
}

std::optional<QString> AudioCache::cachedSourceRevision(
        const QString& serverId, const QString& entityUid) const {
    const auto it = m_entries.constFind(keyOf(serverId, entityUid));
    if (it == m_entries.cend() || it->state != CacheEntry::State::Ready) {
        return std::nullopt;
    }
    return it->sourceRevision;
}

std::optional<QString> AudioCache::filePathFor(
        const QString& serverId, const QString& entityUid, const QString& format) const {
    if (!isSafePathId(serverId) || !isSafePathId(entityUid)) {
        return std::nullopt;
    }
    // A file the cache has, or a part file a download resumes into
    const auto it = m_entries.constFind(keyOf(serverId, entityUid));
    if (it != m_entries.cend() && !it->path.isEmpty()) {
        return absolutePath(it->path);
    }
    const QString extension = extensionFor(format, QByteArray());
    if (extension.isEmpty()) {
        return std::nullopt;
    }
    return absolutePath(relativeAudioPath(serverId, entityUid, extension));
}

TrackState AudioCache::trackState(const QString& serverId, const QString& entityUid) const {
    TrackState state;
    const Key key = keyOf(serverId, entityUid);
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->key == key) {
            state.kind = pDownload->phase == Download::Phase::Queued
                    ? TrackState::Kind::Queued
                    : TrackState::Kind::Downloading;
            state.bytesReceived = pDownload->offset + pDownload->received;
            state.bytesTotal = pDownload->expected;
            return state;
        }
    }
    const auto it = m_entries.constFind(key);
    if (it == m_entries.cend()) {
        return state;
    }
    switch (it->state) {
    case CacheEntry::State::Ready:
        state.kind = TrackState::Kind::Ready;
        state.bytesReceived = it->bytes;
        state.bytesTotal = it->bytes;
        break;
    case CacheEntry::State::Failed:
        state.kind = TrackState::Kind::Failed;
        break;
    case CacheEntry::State::Pending:
    case CacheEntry::State::Downloading:
        break;
    }
    return state;
}

std::optional<TrackKey> AudioCache::trackOfFile(const QString& path) const {
    const QString relativePath = QDir::isAbsolutePath(path)
            ? QDir(m_options.directory).relativeFilePath(path)
            : path;
    if (relativePath.startsWith(QStringLiteral(".."))) {
        return std::nullopt;
    }
    const auto track = trackOfRelativePath(QDir::fromNativeSeparators(relativePath));
    if (!track) {
        return std::nullopt;
    }
    return TrackKey{track->first, track->second};
}

bool AudioCache::remove(const QString& serverId, const QString& entityUid) {
    const Key key = keyOf(serverId, entityUid);
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->key == key) {
            return false;
        }
    }
    const auto it = m_entries.find(key);
    if (it == m_entries.end()) {
        return false;
    }
    const bool hadFile = it->state == CacheEntry::State::Ready;
    evict(key);
    emit usageChanged();
    return hadFile;
}

void AudioCache::pin(const QString& serverId, const QString& entityUid, const QString& reason) {
    if (!isSafePathId(serverId) || !isSafePathId(entityUid) || reason.isEmpty()) {
        return;
    }
    if (reason.startsWith(kSessionPinPrefix)) {
        // Never in the index: nothing of it is left after a restart
        QStringList& reasons = m_sessionPins[keyOf(serverId, entityUid)];
        if (!reasons.contains(reason)) {
            reasons.append(reason);
            emit usageChanged();
        }
        return;
    }
    if (!m_loaded) {
        m_afterLoad.append([this, serverId, entityUid, reason] {
            pin(serverId, entityUid, reason);
        });
        return;
    }
    CacheEntry& entry = entryOf(serverId, entityUid);
    if (entry.pinnedReasons.contains(reason)) {
        return;
    }
    entry.pinnedReasons.append(reason);
    store(entry);
    emit usageChanged();
}

int AudioCache::unpinAll(const QString& serverId, const QString& reason) {
    if (!m_loaded) {
        m_afterLoad.append([this, serverId, reason] {
            unpinAll(serverId, reason);
        });
        return 0;
    }
    int unpinned = 0;
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
        if (it->serverId == serverId && it->pinnedReasons.removeAll(reason) > 0) {
            store(*it);
            ++unpinned;
        }
    }
    if (unpinned > 0) {
        makeRoom(0);
        emit usageChanged();
    }
    return unpinned;
}

void AudioCache::unpin(const QString& serverId, const QString& entityUid, const QString& reason) {
    if (reason.startsWith(kSessionPinPrefix)) {
        const auto session = m_sessionPins.find(keyOf(serverId, entityUid));
        if (session == m_sessionPins.end() || session->removeAll(reason) == 0) {
            return;
        }
        if (session->isEmpty()) {
            m_sessionPins.erase(session);
        }
        if (m_loaded) {
            // What the limit left over for it goes now
            makeRoom(0);
        }
        emit usageChanged();
        return;
    }
    if (!m_loaded) {
        m_afterLoad.append([this, serverId, entityUid, reason] {
            unpin(serverId, entityUid, reason);
        });
        return;
    }
    const auto it = m_entries.find(keyOf(serverId, entityUid));
    if (it == m_entries.end() || it->pinnedReasons.removeAll(reason) == 0) {
        return;
    }
    store(*it);
    makeRoom(0);
    emit usageChanged();
}

void AudioCache::setLimitBytes(qint64 limitBytes) {
    m_options.limitBytes = std::max<qint64>(0, limitBytes);
    if (m_loaded) {
        makeRoom(0);
        emit usageChanged();
    }
}

void AudioCache::refreshCompanions(const QString& serverId, const QString& entityUid) {
    const auto it = m_entries.find(keyOf(serverId, entityUid));
    if (it == m_entries.end() || it->state != CacheEntry::State::Ready ||
            !m_options.companionsOf) {
        return;
    }
    const qint64 bytes = companionBytesOf(m_options.companionsOf, absolutePath(it->path));
    if (bytes == it->companionBytes) {
        return;
    }
    it->companionBytes = bytes;
    makeRoom(0);
    emit usageChanged();
    emit trackChanged(serverId, entityUid);
}

Usage AudioCache::usage() const {
    Usage usage;
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
        const CacheEntry& entry = it.value();
        if (entry.state != CacheEntry::State::Ready) {
            continue;
        }
        ++usage.readyFiles;
        usage.readyBytes += entry.totalBytes();
        if (entry.isPinned()) {
            usage.pinnedBytes += entry.totalBytes();
        } else if (m_sessionPins.contains(it.key())) {
            usage.inUseBytes += entry.totalBytes();
        }
    }
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload->phase == Download::Phase::Queued) {
            ++usage.queuedDownloads;
        } else {
            ++usage.activeDownloads;
        }
    }
    return usage;
}

QList<DownloadInfo> AudioCache::downloads() const {
    QList<DownloadInfo> downloads;
    for (const DownloadPtr& pDownload : m_downloads) {
        DownloadInfo download;
        download.serverId = pDownload->serverId;
        download.entityUid = pDownload->entityUid;
        download.priority = pDownload->priority;
        download.active = pDownload->phase != Download::Phase::Queued;
        download.bytesReceived = pDownload->offset + pDownload->received;
        download.bytesTotal = pDownload->expected;
        downloads.append(download);
    }
    // On their way first, then as pump() takes them
    std::stable_sort(downloads.begin(),
            downloads.end(),
            [](const DownloadInfo& a, const DownloadInfo& b) {
                if (a.active != b.active) {
                    return a.active;
                }
                return a.priority > b.priority;
            });
    return downloads;
}

QList<PinnedSet> AudioCache::pinnedSets(const QString& reasonPrefix) const {
    QList<PinnedSet> sets;
    QHash<QString, qsizetype> indexOf;
    for (const CacheEntry& entry : m_entries) {
        for (const QString& reason : entry.pinnedReasons) {
            if (!reason.startsWith(reasonPrefix)) {
                continue;
            }
            const QString key = entry.serverId + QLatin1Char('\n') + reason;
            const auto found = indexOf.constFind(key);
            qsizetype index = 0;
            if (found == indexOf.cend()) {
                index = sets.size();
                indexOf.insert(key, index);
                sets.append(PinnedSet{entry.serverId, reason});
            } else {
                index = found.value();
            }
            PinnedSet& set = sets[index];
            ++set.tracks;
            if (entry.state == CacheEntry::State::Ready) {
                ++set.readyTracks;
                set.readyBytes += entry.totalBytes();
            }
        }
    }
    std::sort(sets.begin(), sets.end(), [](const PinnedSet& a, const PinnedSet& b) {
        return a.serverId != b.serverId ? a.serverId < b.serverId : a.reason < b.reason;
    });
    return sets;
}

int AudioCache::clear() {
    QSet<Key> downloading;
    for (const DownloadPtr& pDownload : m_downloads) {
        downloading.insert(pDownload->key);
    }
    QList<Key> keys;
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
        if (it->state == CacheEntry::State::Ready && !isKept(it.key(), it.value()) &&
                !downloading.contains(it.key())) {
            keys.append(it.key());
        }
    }
    for (const Key& key : std::as_const(keys)) {
        evict(key);
    }
    if (!keys.isEmpty()) {
        emit usageChanged();
    }
    return static_cast<int>(keys.size());
}

qint64 AudioCache::reservedBytes(const Download* pExcept) const {
    qint64 reserved = 0;
    for (const DownloadPtr& pDownload : m_downloads) {
        if (pDownload.get() == pExcept) {
            continue;
        }
        if (const auto& pProgressive = pDownload->pProgressive) {
            // Its file has its whole size from the start: what is missing
            // counts
            const qint64 size = pProgressive->byteLength();
            if ((pDownload->phase == Download::Phase::Transferring || pDownload->paused) &&
                    size > 0) {
                reserved += std::max<qint64>(
                        0, size - pProgressive->downloadedRanges().coveredBytes());
            }
            continue;
        }
        // A paused download will write the rest of its file too
        if ((!pDownload->partOpen && !pDownload->paused) || pDownload->expected <= 0 ||
                pDownload->relativePath.isEmpty()) {
            continue;
        }
        // What is on the disk, rather than what came in: the worker may
        // not have written all of it yet
        const qint64 written =
                QFileInfo(absolutePath(partPathOf(pDownload->relativePath))).size();
        reserved += std::max<qint64>(0, pDownload->expected - written);
    }
    return reserved;
}

bool AudioCache::makeRoom(qint64 incomingBytes, const Download* pFor) {
    struct Candidate {
        Key key;
        qint64 lastUsedAtMs;
        qint64 bytes;
    };
    qint64 readyBytes = 0;
    std::vector<Candidate> candidates;
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
        if (it->state != CacheEntry::State::Ready) {
            continue;
        }
        readyBytes += it->totalBytes();
        if (!isKept(it.key(), it.value())) {
            candidates.push_back({it.key(), it->lastUsedAtMs, it->totalBytes()});
        }
    }
    // The free space only bounds what comes in: a disk that others fill
    // does not empty the cache.
    const qint64 freeBytes = incomingBytes > 0
            ? m_options.pStorageInfo->bytesAvailable(m_options.directory)
            : -1;
    // The other downloads under way will write the rest of their files too
    const qint64 reserved = reservedBytes(pFor);
    qint64 freedBytes = 0;
    const auto overLimit = [&] {
        return readyBytes - freedBytes + incomingBytes + reserved > m_options.limitBytes;
    };
    const auto shortOfSpace = [&] {
        return freeBytes >= 0 &&
                freeBytes + freedBytes - incomingBytes - reserved < m_options.minFreeBytes;
    };
    if (!overLimit() && !shortOfSpace()) {
        return true;
    }
    std::stable_sort(candidates.begin(),
            candidates.end(),
            [](const Candidate& a, const Candidate& b) {
                return a.lastUsedAtMs < b.lastUsedAtMs;
            });
    for (const Candidate& candidate : candidates) {
        if (!overLimit() && !shortOfSpace()) {
            break;
        }
        evict(candidate.key);
        freedBytes += candidate.bytes;
    }
    if (overLimit()) {
        kLogger.info() << "The cache is over its limit: the rest of it is pinned";
    }
    return !shortOfSpace();
}

bool AudioCache::isKept(const Key& key, const CacheEntry& entry) const {
    return entry.isPinned() || m_sessionPins.contains(key);
}

void AudioCache::evict(const Key& key) {
    const auto it = m_entries.find(key);
    if (it == m_entries.end()) {
        return;
    }
    const CacheEntry entry = it.value();
    m_entries.erase(it);
    const QString path = absolutePath(entry.path);
    const QStringList companions =
            m_options.companionsOf && !entry.path.isEmpty() ? m_options.companionsOf(path)
                                                            : QStringList();
    onWorker([entry, path, companions](Worker& worker) {
        QFile::remove(path);
        for (const QString& companion : companions) {
            QFile::remove(companion);
        }
        worker.index.remove(entry.serverId, entry.entityUid);
    });
    emit evicted(entry.serverId, entry.entityUid);
    emit trackChanged(entry.serverId, entry.entityUid);
}

} // namespace crate::cache

#include "moc_audiocache.cpp"
