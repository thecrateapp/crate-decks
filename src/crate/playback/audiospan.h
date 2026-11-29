#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>
#include <functional>
#include <optional>

namespace crate::playback {

/// Where the audio of a file is: the bytes [start, end), without the tags,
/// the cover and the index of its container. A deck's play position maps
/// onto it to tell which bytes it plays next (plan F4b.PR3). A FLAC with
/// its cover in the head starts its audio a megabyte or more into the file:
/// several seconds of a 40 MB track.
struct AudioSpan {
    qint64 start = 0;
    qint64 end = 0;

    qint64 length() const {
        return end - start;
    }
    bool isValid() const {
        return end > start && start >= 0;
    }
    bool operator==(const AudioSpan& other) const = default;
};

/// `length` bytes of the file at `offset`, or nullopt while they are not
/// there yet (or the file cannot be read).
using ByteReader = std::function<std::optional<QByteArray>(qint64 offset, qint64 length)>;

/// The audio of a file of `fileSize` bytes and type `suffix` ("flac",
/// "m4a", "opus"), from the headers of its container: the metadata blocks
/// of a FLAC (after an ID3v2 tag, if there is one), the `mdat` box of an
/// MP4, the first audio page of an Ogg stream. Reads only a few bytes at a
/// time, at the start of each block, box or page.
///
/// nullopt while a byte it needs is not there yet. The whole file for a
/// type it does not know or a header it cannot follow: the decoder decides
/// then, and the whole file is a fair guess for a stream of frames.
std::optional<AudioSpan> findAudioSpan(
        const QString& suffix, qint64 fileSize, const ByteReader& read);

} // namespace crate::playback
