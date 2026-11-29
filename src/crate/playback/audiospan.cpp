#include "crate/playback/audiospan.h"

#include <QtEndian>

namespace crate::playback {

namespace {

/// Blocks, boxes or pages followed at most: the headers before the audio
/// are a handful; a cover in an Ogg comment spans a page per 64 KiB.
constexpr int kMaxSteps = 4096;

/// Why a step stopped: the bytes it needs are not there, or the header is
/// not what it should be.
enum class Step {
    NeedBytes,
    Unknown,
};

using Found = std::optional<AudioSpan>;

quint32 bigEndian24(const char* pBytes) {
    const auto* const p = reinterpret_cast<const uchar*>(pBytes);
    return (quint32{p[0]} << 16) | (quint32{p[1]} << 8) | quint32{p[2]};
}

/// The size of an ID3v2 tag at `offset`, header included; 0 if there is
/// none.
std::optional<qint64> id3v2Size(qint64 offset, const ByteReader& read, Step* pStep) {
    const std::optional<QByteArray> header = read(offset, 10);
    if (!header) {
        *pStep = Step::NeedBytes;
        return std::nullopt;
    }
    if (!header->startsWith("ID3")) {
        return 0;
    }
    const auto* const p = reinterpret_cast<const uchar*>(header->constData());
    // Synchsafe: 7 bits a byte
    const qint64 size = (qint64{p[6] & 0x7f} << 21) | (qint64{p[7] & 0x7f} << 14) |
            (qint64{p[8] & 0x7f} << 7) | qint64{p[9] & 0x7f};
    // A footer of 10 more bytes
    const bool footer = (p[5] & 0x10) != 0;
    return 10 + size + (footer ? 10 : 0);
}

/// FLAC: "fLaC", then metadata blocks of a 4-byte header each (the last
/// one flagged), then the frames to the end.
Found flacSpan(qint64 fileSize, const ByteReader& read, Step* pStep) {
    const std::optional<qint64> skip = id3v2Size(0, read, pStep);
    if (!skip) {
        return std::nullopt;
    }
    qint64 offset = *skip;
    const std::optional<QByteArray> magic = read(offset, 4);
    if (!magic) {
        *pStep = Step::NeedBytes;
        return std::nullopt;
    }
    if (*magic != QByteArrayLiteral("fLaC")) {
        return std::nullopt;
    }
    offset += 4;
    for (int step = 0; step < kMaxSteps && offset + 4 <= fileSize; ++step) {
        const std::optional<QByteArray> header = read(offset, 4);
        if (!header) {
            *pStep = Step::NeedBytes;
            return std::nullopt;
        }
        const bool last = (static_cast<uchar>(header->at(0)) & 0x80) != 0;
        offset += 4 + bigEndian24(header->constData() + 1);
        if (last) {
            if (offset >= fileSize) {
                return std::nullopt;
            }
            return AudioSpan{offset, fileSize};
        }
    }
    return std::nullopt;
}

/// MP4: top-level boxes of a 32-bit size (64-bit after the type when it is
/// 1, to the end of the file when it is 0) and a type; the samples are in
/// `mdat`.
Found mp4Span(qint64 fileSize, const ByteReader& read, Step* pStep) {
    qint64 offset = 0;
    for (int step = 0; step < kMaxSteps && offset + 8 <= fileSize; ++step) {
        const std::optional<QByteArray> header = read(offset, 8);
        if (!header) {
            *pStep = Step::NeedBytes;
            return std::nullopt;
        }
        qint64 size = qFromBigEndian<quint32>(header->constData());
        qint64 headerSize = 8;
        if (size == 1) {
            const std::optional<QByteArray> large = read(offset + 8, 8);
            if (!large) {
                *pStep = Step::NeedBytes;
                return std::nullopt;
            }
            size = static_cast<qint64>(qFromBigEndian<quint64>(large->constData()));
            headerSize = 16;
        } else if (size == 0) {
            size = fileSize - offset;
        }
        if (size < headerSize) {
            return std::nullopt;
        }
        if (header->mid(4, 4) == QByteArrayLiteral("mdat")) {
            return AudioSpan{offset + headerSize, std::min(fileSize, offset + size)};
        }
        offset += size;
    }
    return std::nullopt;
}

/// Ogg: pages of a 27-byte header, a segment table and their segments; the
/// header packets (OpusHead, OpusTags) end on pages of granule position 0,
/// and the audio starts on the first page that has another one.
Found oggSpan(qint64 fileSize, const ByteReader& read, Step* pStep) {
    qint64 offset = 0;
    for (int step = 0; step < kMaxSteps && offset + 27 <= fileSize; ++step) {
        const std::optional<QByteArray> header = read(offset, 27);
        if (!header) {
            *pStep = Step::NeedBytes;
            return std::nullopt;
        }
        if (!header->startsWith("OggS")) {
            return std::nullopt;
        }
        if (qFromLittleEndian<qint64>(header->constData() + 6) != 0) {
            return AudioSpan{offset, fileSize};
        }
        const int segments = static_cast<uchar>(header->at(26));
        const std::optional<QByteArray> table = read(offset + 27, segments);
        if (!table) {
            *pStep = Step::NeedBytes;
            return std::nullopt;
        }
        qint64 body = 0;
        for (const char lacing : *table) {
            body += static_cast<uchar>(lacing);
        }
        offset += 27 + segments + body;
    }
    return std::nullopt;
}

} // namespace

std::optional<AudioSpan> findAudioSpan(
        const QString& suffix, qint64 fileSize, const ByteReader& read) {
    if (fileSize <= 0) {
        return std::nullopt;
    }
    const AudioSpan wholeFile{0, fileSize};
    const QString type = suffix.toLower();
    Step step = Step::Unknown;
    Found found;
    if (type == QLatin1String("flac")) {
        found = flacSpan(fileSize, read, &step);
    } else if (type == QLatin1String("m4a") || type == QLatin1String("mp4") ||
            type == QLatin1String("aac")) {
        found = mp4Span(fileSize, read, &step);
    } else if (type == QLatin1String("opus") || type == QLatin1String("ogg")) {
        found = oggSpan(fileSize, read, &step);
    } else {
        return wholeFile;
    }
    if (found && found->isValid()) {
        return found;
    }
    if (step == Step::NeedBytes) {
        return std::nullopt;
    }
    return wholeFile;
}

} // namespace crate::playback
