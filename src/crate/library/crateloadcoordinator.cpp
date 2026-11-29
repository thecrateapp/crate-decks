#include "crate/library/crateloadcoordinator.h"

#include <QFileInfo>
#include <QtConcurrentRun>

#include "control/controlobject.h"
#include "library/trackcollectionmanager.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "preferences/dialog/dlgprefdeck.h"
#include "track/track.h"
#include "util/logger.h"

namespace crate::library {

namespace {

const mixxx::Logger kLogger("crate::library::CrateLoadCoordinator");

/// Whether the deck `group` plays; false for a deck that does not exist.
bool isPlaying(const QString& group) {
    const ControlObject* pPlay = ControlObject::getControl(
            ConfigKey(group, QStringLiteral("play")), ControlFlag::NoAssertIfMissing);
    return pPlay && pPlay->get() > 0.0;
}

/// Gives a library track whose file is not there yet what Crate knows of
/// it; what the track has already stays.
void fillInTags(Track* pTrack, const CrateTrackTags& tags) {
    if (pTrack->getTitle().isEmpty() && !tags.title.isEmpty()) {
        pTrack->setTitle(tags.title);
    }
    if (pTrack->getArtist().isEmpty() && !tags.artist.isEmpty()) {
        pTrack->setArtist(tags.artist);
    }
    if (pTrack->getAlbum().isEmpty() && !tags.album.isEmpty()) {
        pTrack->setAlbum(tags.album);
    }
    if (pTrack->getGenre().isEmpty() && !tags.genre.isEmpty()) {
        pTrack->updateGenre(tags.genre);
    }
    if (pTrack->getDuration() <= 0.0 && tags.durationMs && *tags.durationMs > 0) {
        pTrack->setDuration(static_cast<double>(*tags.durationMs) / 1000.0);
    }
}

} // namespace

CrateLoadCoordinator::CrateLoadCoordinator(Options options, QObject* parent)
        : QObject(parent),
          m_pCache(options.pCache),
          m_pConfig(std::move(options.pConfig)),
          m_trackOfFile(std::move(options.trackOfFile)),
          m_trackIdsOfFiles(std::move(options.trackIdsOfFiles)),
          m_trackById(std::move(options.trackById)),
          m_trackInLibrary(std::move(options.trackInLibrary)),
          m_prepareTrack(std::move(options.prepareTrack)),
          m_readTrack(std::move(options.readTrack)),
          m_readCover(std::move(options.readCover)),
          m_applyAnalysis(std::move(options.applyAnalysis)) {
    // As many as decks load at once, usually
    m_preparePool.setMaxThreadCount(2);
    m_coverPool.setMaxThreadCount(1);
    if (m_pCache && m_readTrack && m_prepareTrack && m_trackInLibrary) {
        connect(m_pCache.data(),
                &cache::AudioCache::trackChanged,
                this,
                &CrateLoadCoordinator::onCacheTrackChanged);
    }
    if (options.pPlayerInfo) {
        connect(options.pPlayerInfo,
                &PlayerInfo::trackChanged,
                this,
                [this](const QString& group, TrackPointer pNewTrack, TrackPointer pOldTrack) {
                    Q_UNUSED(group);
                    Q_UNUSED(pOldTrack);
                    onPlayerTrackChanged(pNewTrack);
                });
    }
}

std::function<QList<TrackId>(const QStringList& paths)> CrateLoadCoordinator::trackIdsOfFilesIn(
        TrackCollectionManager* pCollection) {
    return [pCollection](const QStringList& paths) {
        if (!pCollection || paths.isEmpty()) {
            return QList<TrackId>();
        }
        // Adds the files the library does not have yet in one transaction
        QList<TrackId> trackIds = pCollection->resolveTrackIdsFromLocations(paths);
        if (trackIds.size() != paths.size()) {
            // The library did not take one of them: which, one at a time
            trackIds.clear();
            for (const QString& path : paths) {
                const QList<TrackId> found = pCollection->resolveTrackIdsFromLocations({path});
                trackIds.append(found.isEmpty() ? TrackId() : found.first());
            }
        }
        return trackIds;
    };
}

QList<TrackId> CrateLoadCoordinator::trackIdsForAutoDj(const QList<CrateQueuedTrack>& tracks) {
    if (!m_pCache || !m_trackIdsOfFiles) {
        return {};
    }
    QStringList paths;
    QList<const CrateQueuedTrack*> taken;
    paths.reserve(tracks.size());
    taken.reserve(tracks.size());
    for (const CrateQueuedTrack& queued : tracks) {
        const CrateTrackRef& track = queued.track;
        const std::optional<QString> path =
                m_pCache->filePathFor(track.serverId, track.entityUid, track.hints.format);
        if (!path) {
            kLogger.info() << "Not adding" << track.entityUid
                           << "to Auto DJ: its file has no name until it downloads";
            continue;
        }
        paths.append(*path);
        taken.append(&queued);
    }
    const QList<TrackId> libraryIds = m_trackIdsOfFiles(paths);
    QList<TrackId> trackIds;
    trackIds.reserve(libraryIds.size());
    for (qsizetype i = 0; i < libraryIds.size() && i < taken.size(); ++i) {
        const TrackId& trackId = libraryIds[i];
        if (!trackId.isValid()) {
            kLogger.warning() << "The library does not take" << paths[i];
            continue;
        }
        trackIds.append(trackId);
        if (!m_trackById || m_tagged.contains(trackId) || QFileInfo::exists(paths[i])) {
            // Cached, so its file has the tags, or tagged before
            continue;
        }
        if (const TrackPointer pTrack = m_trackById(trackId)) {
            // Saved as the pointer goes; the file's own tags replace them
            // once it is there
            fillInTags(pTrack.get(), taken[i]->tags);
            m_tagged.insert(trackId);
        }
    }
    return trackIds;
}

void CrateLoadCoordinator::onPlayerTrackChanged(const TrackPointer& pTrack) {
    if (!pTrack || !m_pCache) {
        return;
    }
    // A Crate track that a player loaded some other way than requestLoad()
    const std::optional<cache::TrackKey> track = m_pCache->trackOfFile(pTrack->getLocation());
    if (track) {
        analyseOnce(pTrack, track->serverId, track->entityUid);
    }
}

CrateLoadCoordinator::~CrateLoadCoordinator() {
    // The downloads nobody waits for any more stop
    for (auto it = m_pending.cbegin(); it != m_pending.cend(); ++it) {
        if (it->pTicket) {
            it->pTicket->cancel();
        }
    }
    // A file read for the library still goes into it: the track cache cannot
    // save a track that is in no library
    for (auto it = m_preparing.cbegin(); it != m_preparing.cend(); ++it) {
        it->pWatcher->waitForFinished();
        const TrackPointer pPrepared = it->pWatcher->result();
        if (pPrepared && m_trackOfFile) {
            m_trackOfFile(it.key());
        }
    }
    m_preparing.clear();
    m_preparePool.waitForDone();
    m_coverPool.waitForDone();
    // Saved as they go
    m_unread.clear();
    m_unreadPaths.clear();
}

QString CrateLoadCoordinator::keyOf(const QString& serverId, const QString& entityUid) {
    return serverId + QLatin1Char('\n') + entityUid.toLower();
}

bool CrateLoadCoordinator::isCached(const QString& serverId, const QString& entityUid) const {
    return m_pCache && m_pCache->cachedPath(serverId, entityUid).has_value();
}

TrackPointer CrateLoadCoordinator::cachedTrack(const QString& serverId, const QString& entityUid) {
    if (!m_pCache) {
        return TrackPointer();
    }
    const std::optional<QString> path = m_pCache->cachedPath(serverId, entityUid);
    if (!path) {
        return TrackPointer();
    }
    if (!m_prepareTrack || !m_trackInLibrary) {
        return trackOf(*path, serverId, entityUid);
    }
    const TrackPointer pTrack = libraryTrackOf(*path);
    if (!pTrack) {
        // Its file is read off the main thread: the track is there next time
        whenInLibrary(*path, [this, serverId, entityUid](const TrackPointer& pAdded) {
            if (pAdded) {
                analyseOnce(pAdded, serverId, entityUid);
            }
        });
        return TrackPointer();
    }
    analyseOnce(pTrack, serverId, entityUid);
    return pTrack;
}

bool CrateLoadCoordinator::loadsAtOnce(const QString& serverId, const QString& entityUid) const {
    if (!m_pCache) {
        return false;
    }
    const std::optional<QString> path = m_pCache->cachedPath(serverId, entityUid);
    if (!path) {
        return false;
    }
    // Without a database query: a file the library has had in this run
    return !m_prepareTrack || !m_trackInLibrary || m_inLibrary.contains(*path);
}

TrackPointer CrateLoadCoordinator::libraryTrackOf(const QString& path) const {
    if (!m_trackInLibrary || m_preparing.contains(path) || m_unread.contains(path)) {
        return TrackPointer();
    }
    TrackPointer pTrack = m_trackInLibrary(path);
    if (!pTrack || !pTrack->getId().isValid()) {
        // Not in the library, or read for it right now
        return TrackPointer();
    }
    m_inLibrary.insert(path);
    return pTrack;
}

void CrateLoadCoordinator::whenInLibrary(const QString& path, LibraryTrackCallback callback) {
    if (!m_prepareTrack || !m_trackInLibrary) {
        callback(m_trackOfFile ? m_trackOfFile(path) : TrackPointer());
        return;
    }
    auto it = m_preparing.find(path);
    if (it == m_preparing.end()) {
        // A library track never read from its file, held since its download
        // started: read into it
        const TrackPointer pUnread = m_unread.value(path);
        if (!pUnread) {
            if (const TrackPointer pTrack = libraryTrackOf(path)) {
                callback(pTrack);
                return;
            }
        }
        Preparation preparation;
        preparation.pWatcher = new QFutureWatcher<TrackPointer>(this);
        connect(preparation.pWatcher,
                &QFutureWatcher<TrackPointer>::finished,
                this,
                [this, path] {
                    onPrepared(path);
                });
        if (pUnread && m_readTrack) {
            preparation.pWatcher->setFuture(QtConcurrent::run(&m_preparePool,
                    [read = m_readTrack, pUnread] {
                        read(pUnread);
                        return pUnread;
                    }));
        } else {
            preparation.pWatcher->setFuture(QtConcurrent::run(&m_preparePool,
                    [prepare = m_prepareTrack, path] {
                        return prepare(path);
                    }));
        }
        it = m_preparing.insert(path, preparation);
    }
    it->callbacks.append(std::move(callback));
}

void CrateLoadCoordinator::onPrepared(const QString& path) {
    const auto it = m_preparing.find(path);
    if (it == m_preparing.end()) {
        return;
    }
    const Preparation preparation = it.value();
    m_preparing.erase(it);
    // Keeps the prepared track in the track cache until the library takes it
    TrackPointer pPrepared = preparation.pWatcher->result();
    preparation.pWatcher->deleteLater();
    // The file is read: what is left is its library row, unless it is a
    // library track read in place
    TrackPointer pTrack = m_unread.take(path);
    if (pTrack) {
        if (const std::optional<cache::TrackKey> track =
                        m_pCache ? m_pCache->trackOfFile(path) : std::nullopt) {
            m_unreadPaths.remove(keyOf(track->serverId, track->entityUid));
        }
    } else if (m_trackOfFile) {
        pTrack = m_trackOfFile(path);
    }
    pPrepared.reset();
    if (pTrack && pTrack->getId().isValid()) {
        m_inLibrary.insert(path);
    }
    for (const LibraryTrackCallback& callback : preparation.callbacks) {
        callback(pTrack);
    }
    if (pTrack && pTrack->getId().isValid() && m_readCover) {
        // The track is in the deck: its cover follows. Held until then, so
        // that the track cache saves it with the cover
        m_coverPool.start([readCover = m_readCover, pTrack] {
            readCover(pTrack);
        });
    }
}

void CrateLoadCoordinator::onCacheTrackChanged(
        const QString& serverId, const QString& entityUid) {
    const QString key = keyOf(serverId, entityUid);
    const cache::TrackState::Kind kind = m_pCache->trackState(serverId, entityUid).kind;
    if (kind == cache::TrackState::Kind::Downloading) {
        // Sent for every chunk: the start only
        if (m_downloadsSeen.contains(key)) {
            return;
        }
        // Named once the server has answered
        const std::optional<QString> path = m_pCache->filePathFor(serverId, entityUid, QString());
        if (!path) {
            return;
        }
        m_downloadsSeen.insert(key);
        if (m_unreadPaths.contains(key) || QFileInfo::exists(*path)) {
            return;
        }
        // Without its file, the database gives the track without reading
        // anything
        TrackPointer pTrack = m_trackInLibrary(*path);
        if (!pTrack || !pTrack->getId().isValid() ||
                pTrack->getSourceSynchronizedAt().isValid()) {
            return;
        }
        m_unread.insert(*path, std::move(pTrack));
        m_unreadPaths.insert(key, *path);
        return;
    }
    m_downloadsSeen.remove(key);
    const auto it = m_unreadPaths.constFind(key);
    if (it == m_unreadPaths.cend()) {
        return;
    }
    if (kind == cache::TrackState::Kind::Ready) {
        // Read on a worker, then let go of (onPrepared())
        whenInLibrary(it.value(), [](const TrackPointer& pTrack) {
            Q_UNUSED(pTrack);
        });
        return;
    }
    // The download stopped or failed: held again when it starts again
    releaseUnread(key);
}

void CrateLoadCoordinator::releaseUnread(const QString& key) {
    const QString path = m_unreadPaths.take(key);
    if (!path.isEmpty() && !m_preparing.contains(path)) {
        m_unread.remove(path);
    }
}

TrackPointer CrateLoadCoordinator::trackOf(
        const QString& path, const QString& serverId, const QString& entityUid) {
    if (!m_trackOfFile) {
        return TrackPointer();
    }
    TrackPointer pTrack = m_trackOfFile(path);
    if (!pTrack) {
        kLogger.warning() << "The library does not take the cached file" << path;
        return pTrack;
    }
    analyseOnce(pTrack, serverId, entityUid);
    return pTrack;
}

void CrateLoadCoordinator::analyseOnce(
        const TrackPointer& pTrack, const QString& serverId, const QString& entityUid) {
    const QString key = keyOf(serverId, entityUid);
    if (m_applyAnalysis && !m_analysed.contains(key)) {
        m_analysed.insert(key);
        m_applyAnalysis(pTrack, serverId, entityUid);
    }
}

void CrateLoadCoordinator::requestLoad(
        const CrateTrackRef& track, const QString& group, bool play) {
    cancel(group);
    if (!m_pCache) {
        return;
    }
    PendingLoad load;
    load.track = track;
    load.play = play;
    cache::CacheTicket* pTicket = m_pCache->ensure(
            track.serverId, track.entityUid, cache::Priority::Deck, track.hints);
    load.pTicket = pTicket;
    m_pending.insert(group, load);
    connect(pTicket, &cache::CacheTicket::ready, this, [this, group, pTicket](const QString& path) {
        onReady(group, pTicket, path);
    });
    connect(pTicket,
            &cache::CacheTicket::failed,
            this,
            [this, group, pTicket](const crate::Error& error) {
                const auto it = m_pending.constFind(group);
                if (it == m_pending.cend() || it->pTicket != pTicket) {
                    return;
                }
                const CrateTrackRef failed = it->track;
                m_pending.remove(group);
                kLogger.warning() << "Cannot load" << failed.entityUid << "into" << group << ":"
                                  << error.message;
                emit loadFailed(failed.serverId, failed.entityUid, error);
            });
}

void CrateLoadCoordinator::onReady(
        const QString& group, cache::CacheTicket* pTicket, const QString& path) {
    const auto it = m_pending.find(group);
    if (it == m_pending.end() || it->pTicket != pTicket) {
        return;
    }
    it->pTicket = nullptr;
    const quint64 wait = ++m_lastWait;
    it->wait = wait;
    // Waits on: a newer load to the group replaces this one
    whenInLibrary(path, [this, group, wait](const TrackPointer& pTrack) {
        const auto waiting = m_pending.constFind(group);
        if (waiting == m_pending.cend() || waiting->wait != wait) {
            return;
        }
        const PendingLoad load = waiting.value();
        m_pending.remove(group);
        finishLoad(group, load, pTrack);
    });
}

void CrateLoadCoordinator::finishLoad(
        const QString& group, const PendingLoad& load, const TrackPointer& pTrack) {
    if (!pTrack) {
        kLogger.warning() << "The library does not take the cached file of"
                          << load.track.entityUid;
        return;
    }
    analyseOnce(pTrack, load.track.serverId, load.track.entityUid);
    if (group.isEmpty()) {
        // As a double click: the first stopped deck, if there is one
        emit loadTrackIntoNextAvailableDeck(pTrack);
        return;
    }
    if (!mayLoadInto(group, m_pConfig)) {
        // The deck started playing while the track downloaded
        kLogger.info() << "Not loading" << load.track.entityUid << "into the playing" << group;
        return;
    }
    emit loadTrackToPlayer(pTrack, group, load.play);
}

void CrateLoadCoordinator::cancel(const QString& group) {
    const auto it = m_pending.find(group);
    if (it == m_pending.end()) {
        return;
    }
    const QPointer<cache::CacheTicket> pTicket = it->pTicket;
    m_pending.erase(it);
    if (pTicket) {
        pTicket->cancel();
    }
}

bool CrateLoadCoordinator::isLoadPending(const QString& group) const {
    return m_pending.contains(group);
}

void CrateLoadCoordinator::download(const QList<CrateTrackRef>& tracks,
        cache::Priority priority,
        const QString& pinReason) {
    if (!m_pCache) {
        return;
    }
    for (const CrateTrackRef& track : tracks) {
        if (!pinReason.isEmpty()) {
            m_pCache->pin(track.serverId, track.entityUid, pinReason);
        }
        // The ticket deletes itself when the download ends
        cache::CacheTicket* pTicket =
                m_pCache->ensure(track.serverId, track.entityUid, priority, track.hints);
        connect(pTicket,
                &cache::CacheTicket::failed,
                this,
                [track](const crate::Error& error) {
                    kLogger.warning() << "Cannot download" << track.entityUid << ":"
                                      << error.message;
                });
    }
}

bool CrateLoadCoordinator::removeFromCache(const QString& serverId, const QString& entityUid) {
    if (!m_pCache) {
        return false;
    }
    m_analysed.remove(keyOf(serverId, entityUid));
    return m_pCache->remove(serverId, entityUid);
}

bool CrateLoadCoordinator::mayLoadInto(const QString& group, const UserSettingsPointer& pConfig) {
    if (group.isEmpty() || PlayerManager::isPreviewDeckGroup(group) || !isPlaying(group)) {
        return true;
    }
    if (!PlayerManager::isDeckGroup(group)) {
        // A playing sampler: the track menu offers no load into it either
        return false;
    }
    // The rule of WTrackTableView::loadSelectedTrackToGroup()
    if (!pConfig) {
        return false;
    }
    if (pConfig->exists(kConfigKeyLoadWhenDeckPlaying)) {
        switch (static_cast<LoadWhenDeckPlaying>(
                pConfig->getValueString(kConfigKeyLoadWhenDeckPlaying).toInt())) {
        case LoadWhenDeckPlaying::Allow:
        case LoadWhenDeckPlaying::AllowButStopDeck:
            return true;
        case LoadWhenDeckPlaying::Reject:
            return false;
        }
        return false;
    }
    // The older form of the preference
    return pConfig->getValue<bool>(kConfigKeyAllowTrackLoadToPlayingDeck);
}

} // namespace crate::library

#include "moc_crateloadcoordinator.cpp"
