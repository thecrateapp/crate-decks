#pragma once

#include <QString>

#include "track/track_decl.h"

class TrackCollectionManager;

namespace crate::library {

/// The library's track of a file, from the track cache or the database,
/// never adding it; nullptr if the library has none. Also for a file that is
/// not there (yet), which TrackCollectionManager::getTrackByRef() does not
/// find: without its file a track has no canonical location. The database
/// then reads nothing from the file. Main thread.
TrackPointer libraryTrackOfFile(TrackCollectionManager* pCollection, const QString& path);

/// The library's track of a file, adding the file if the library does not
/// have it yet, as TrackCollectionManager::getOrAddTrack() but without
/// guessing the cover of a track it adds without one: getOrAddTrack() reads
/// that track's embedded cover again, on Qt's global thread pool (on the
/// main thread in tests). For a file read with prepareTrackForLibrary(),
/// whose cover readCoverFromFile() reads once the track is loaded. Main
/// thread; nullptr if the library does not take the file.
TrackPointer addFileToLibrary(TrackCollectionManager* pCollection, const QString& path);

/// Reads the tags of a file that the library does not have yet, as TrackDAO
/// does when it adds one, into the track object of the global track cache,
/// so that the main thread does not have to. Its embedded cover is left for
/// readCoverFromFile().
///
/// Adding a file to the library reads its tags and decodes, scales and
/// hashes its embedded cover: 40-90 ms for the files of the dev stack (G3,
/// 2026-11-11), over the 16 ms the main thread may block (design §9). Run
/// this on a worker first; addFileToLibrary() on the main thread then finds
/// the prepared track in the cache and only writes its library row.
///
/// Only for a file the library does not have: a track of the library must
/// come from the database. The caller keeps the returned track until
/// addFileToLibrary() has taken it, because the cache cannot save a track
/// that is in no library. Thread-safe. Returns nullptr for a file upstream
/// cannot read or that another track holds.
TrackPointer prepareTrackForLibrary(const QString& path, const SyncTrackMetadataParams& params);

/// Reads the tags of a library track that has never been read from its
/// file, as TrackDAO::getTrackById() does the first time it takes the track
/// from the database with the file there (60-74 ms with the cover for the
/// files of the dev stack, G3, 2026-11-12). Such is the track of a Crate
/// file that was queued in Auto DJ before it was downloaded. Run this on a
/// worker with the track held in the track cache from before its file came:
/// the database then gives that track, read, without touching the file on
/// the main thread. Its embedded cover is left for readCoverFromFile().
/// Thread-safe; nothing for a track read already.
void readLibraryTrackFromFile(const TrackPointer& pTrack, const SyncTrackMetadataParams& params);

/// Reads the cover of a track whose tags prepareTrackForLibrary() or
/// readLibraryTrackFromFile() read, as upstream reads it with them: the
/// embedded one, else an image file next to it. Decoding and hashing an
/// embedded cover is most of what reading a file takes (70-390 ms against
/// 3-7 ms without one for the dev stack's FLACs, G3, 2026-11-29), so it runs
/// on a worker after the track has gone to the deck, whose cover follows the
/// track's coverArtUpdated(). Thread-safe; nothing for a track whose cover
/// was looked for already or that the user chose.
void readCoverFromFile(const TrackPointer& pTrack);

} // namespace crate::library
