#include "crate/stems/sidecarsource.h"

#include <QDateTime>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QUrl>
#include <algorithm>

#include "crate/stems/stemsidecar.h"
#include "crate/ui/skin/stemcolors.h"
#include "sources/soundsourceflac.h"
#include "track/steminfoimporter.h"
#include "track/track.h"
#include "util/logger.h"
#include "util/sample.h"

namespace crate {

namespace {

const mixxx::Logger kLogger("crate::SidecarSource");

/// Frames a stem selection decodes at a time before mixing them.
constexpr SINT kSelectionFrames = 4096;

/// The sidecar keeps its samples at StemSidecar::kScale.
constexpr CSAMPLE kGain = static_cast<CSAMPLE>(1.0 / StemSidecar::kScale);

/// A file's identity for the validity cache: its size and modification time.
struct FileStamp {
    qint64 size = -1;
    QDateTime modified;

    static FileStamp of(const QString& path) {
        const QFileInfo info(path);
        if (!info.exists()) {
            return {};
        }
        return {info.size(), info.lastModified()};
    }
    bool operator==(const FileStamp& other) const = default;
};

struct Checked {
    FileStamp original;
    FileStamp sidecar;
    bool valid = false;
};

QMutex s_checkedMutex;
QHash<QString, Checked> s_checked;

/// StemSidecar::isValidFor(), kept while neither file changes: the check
/// decodes excerpts of the original, and a deck loads the same track often.
bool isValidSidecar(const TrackPointer& pTrack, const QString& sidecarPath) {
    const FileStamp original = FileStamp::of(pTrack->getLocation());
    const FileStamp sidecar = FileStamp::of(sidecarPath);
    {
        const QMutexLocker locker(&s_checkedMutex);
        const auto it = s_checked.constFind(sidecarPath);
        if (it != s_checked.constEnd() && it->original == original && it->sidecar == sidecar) {
            return it->valid;
        }
    }
    QString reason;
    const bool valid = StemSidecar::isValidFor(pTrack, sidecarPath, &reason);
    if (!valid) {
        kLogger.info() << "Not playing the stems of" << pTrack->getLocation() << ":" << reason;
    }
    const QMutexLocker locker(&s_checkedMutex);
    s_checked.insert(sidecarPath, Checked{original, sidecar, valid});
    return valid;
}

} // namespace

SidecarSource::SidecarSource(const QString& sidecarPath, mixxx::StemChannelSelection stemMask)
        : mixxx::AudioSource(QUrl::fromLocalFile(sidecarPath)),
          m_pFlac(std::make_shared<mixxx::SoundSourceFLAC>(QUrl::fromLocalFile(sidecarPath))),
          m_stemMask(stemMask) {
}

SidecarSource::~SidecarSource() {
    close();
}

void SidecarSource::close() {
    m_pFlac->close();
}

mixxx::AudioSource::OpenResult SidecarSource::tryOpen(
        OpenMode mode, const OpenParams& /*params*/) {
    const OpenResult result = m_pFlac->open(mode);
    if (result != OpenResult::Succeeded) {
        return result;
    }
    const mixxx::audio::SignalInfo& signal = m_pFlac->getSignalInfo();
    if (signal.getChannelCount() != StemSidecar::kChannels) {
        kLogger.warning() << "A sidecar has" << signal.getChannelCount() << "channels:"
                          << getUrlString();
        return OpenResult::Failed;
    }
    const bool mixed = m_stemMask != mixxx::StemChannelSelection();
    if (!initChannelCountOnce(mixed ? mixxx::audio::ChannelCount::stereo()
                                    : mixxx::audio::ChannelCount::stem()) ||
            !initSampleRateOnce(signal.getSampleRate()) ||
            !initFrameIndexRangeOnce(m_pFlac->frameIndexRange())) {
        return OpenResult::Failed;
    }
    if (m_pFlac->getBitrate().isValid()) {
        initBitrateOnce(m_pFlac->getBitrate());
    }
    if (mixed) {
        mixxx::SampleBuffer(kSelectionFrames * StemSidecar::kChannels).swap(m_stems);
    }
    return OpenResult::Succeeded;
}

mixxx::ReadableSampleFrames SidecarSource::readSampleFramesClamped(
        const mixxx::WritableSampleFrames& sampleFrames) {
    if (m_stemMask == mixxx::StemChannelSelection()) {
        // All eight channels, decoded where the caller wants them
        const mixxx::ReadableSampleFrames readable = m_pFlac->readSampleFrames(sampleFrames);
        if (sampleFrames.writableData() && readable.readableLength() > 0) {
            DEBUG_ASSERT(readable.readableData() == sampleFrames.writableData());
            SampleUtil::applyGain(sampleFrames.writableData(), kGain, readable.readableLength());
        }
        return readable;
    }

    // A selection of stems, mixed into stereo
    const mixxx::IndexRange range = sampleFrames.frameIndexRange();
    CSAMPLE* const pOutput = sampleFrames.writableData();
    SINT done = 0;
    while (done < range.length()) {
        const SINT count = std::min(kSelectionFrames, range.length() - done);
        const mixxx::IndexRange request = mixxx::IndexRange::forward(range.start() + done, count);
        const mixxx::ReadableSampleFrames readable = m_pFlac->readSampleFrames(
                mixxx::WritableSampleFrames(request, mixxx::SampleBuffer::WritableSlice(m_stems)));
        const SINT frames = readable.frameIndexRange().length();
        if (pOutput) {
            const CSAMPLE* pStems = readable.readableData();
            for (SINT frame = 0; frame < frames; ++frame) {
                CSAMPLE left = 0;
                CSAMPLE right = 0;
                for (int stem = 0; stem < mixxx::kMaxSupportedStems; ++stem) {
                    if (m_stemMask.testFlag(static_cast<mixxx::StemChannel>(1 << stem))) {
                        left += pStems[StemSidecar::kChannels * frame + 2 * stem];
                        right += pStems[StemSidecar::kChannels * frame + 2 * stem + 1];
                    }
                }
                pOutput[2 * (done + frame)] = left * kGain;
                pOutput[2 * (done + frame) + 1] = right * kGain;
            }
        }
        done += frames;
        if (frames < count) {
            break;
        }
    }
    return mixxx::ReadableSampleFrames(mixxx::IndexRange::forward(range.start(), done),
            mixxx::SampleBuffer::ReadableSlice(pOutput, pOutput ? 2 * done : 0));
}

QList<StemInfo> sidecarStemInfos() {
    const std::array<QColor, 4> colours = stemColors();
    return {
            StemInfo(QStringLiteral("Drums"), colours[0]),
            StemInfo(QStringLiteral("Bass"), colours[1]),
            StemInfo(QStringLiteral("Other"), colours[2]),
            StemInfo(QStringLiteral("Vocals"), colours[3]),
    };
}

bool hasSidecarStems(const Track& track) {
    return track.hasStem() && !mixxx::StemInfoImporter::maybeStemFile(track.getLocation());
}

mixxx::AudioSourcePointer openMainDeckSource(const TrackPointer& pTrack,
        mixxx::AudioSourcePointer pOriginal,
        mixxx::StemChannelSelection stemMask) {
    if (!pTrack || !pOriginal) {
        return pOriginal;
    }
    const QString location = pTrack->getLocation();
    if (mixxx::StemInfoImporter::maybeStemFile(location)) {
        // A stem file plays its own stems
        return pOriginal;
    }
    const QString sidecarPath = StemSidecar::pathFor(location);
    if (QFileInfo::exists(sidecarPath) && isValidSidecar(pTrack, sidecarPath)) {
        auto pSidecar = std::make_shared<SidecarSource>(sidecarPath, stemMask);
        if (pSidecar->open(mixxx::AudioSource::OpenMode::Strict) ==
                        mixxx::AudioSource::OpenResult::Succeeded &&
                pSidecar->frameIndexRange() == pOriginal->frameIndexRange()) {
            pOriginal->close();
            pTrack->setStemInfos(sidecarStemInfos());
            kLogger.debug() << "Playing the stems of" << location;
            return pSidecar;
        }
        kLogger.warning() << "Cannot play the sidecar" << sidecarPath << "of" << location
                          << ": frames" << pSidecar->frameIndexRange() << "against"
                          << pOriginal->frameIndexRange();
    }
    // No stems, or no longer: the deck plays the file
    pTrack->setStemInfos({});
    return pOriginal;
}

} // namespace crate
