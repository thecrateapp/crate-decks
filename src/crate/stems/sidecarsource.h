#pragma once

#include <QList>
#include <QString>
#include <memory>

#include "engine/engine.h"
#include "sources/audiosource.h"
#include "track/steminfo.h"
#include "track/track_decl.h"
#include "util/samplebuffer.h"

namespace mixxx {
class SoundSourceFLAC;
} // namespace mixxx

namespace crate {

/// Plays a track's stem sidecar (STEM-D9, plan ST6.PR1): the sidecar's eight
/// channels, drums, bass, other and vocals, at full scale (the file keeps
/// them at StemSidecar::kScale). With a stem selection, as upstream's "load
/// stems" menu asks for, it mixes the selected stems into stereo instead.
///
/// The sidecar has the frames of Decks' decode of the original, so a frame
/// of the sidecar is the same frame of the original.
class SidecarSource : public mixxx::AudioSource {
  public:
    SidecarSource(const QString& sidecarPath, mixxx::StemChannelSelection stemMask);
    ~SidecarSource() override;

    void close() override;

  protected:
    OpenResult tryOpen(OpenMode mode, const OpenParams& params) override;
    mixxx::ReadableSampleFrames readSampleFramesClamped(
            const mixxx::WritableSampleFrames& sampleFrames) override;

  private:
    std::shared_ptr<mixxx::SoundSourceFLAC> m_pFlac;
    const mixxx::StemChannelSelection m_stemMask;
    /// The eight channels of a selection that is mixed into stereo.
    mixxx::SampleBuffer m_stems;
};

/// The stems a sidecar gives a track: drums, bass, other and vocals, in
/// Decks' stem colours (stemColors(), the tokens).
QList<StemInfo> sidecarStemInfos();

/// What a main deck plays for `pTrack` (the hook in CachingReaderWorker):
/// the sidecar beside its file when it is valid for the file
/// (StemSidecar::isValidFor()), and `pOriginal` otherwise. A track that plays
/// its sidecar gets sidecarStemInfos(), so the deck shows its stems; one that
/// no longer has a valid sidecar loses them. A stem file of its own (NI
/// STEM) keeps its stems and its source.
///
/// The check decodes a few excerpts of the file: its result is kept while
/// neither file changes. Call it on the deck's reader thread.
mixxx::AudioSourcePointer openMainDeckSource(const TrackPointer& pTrack,
        mixxx::AudioSourcePointer pOriginal,
        mixxx::StemChannelSelection stemMask);

/// Whether the track's stems come from its sidecar rather than from its file.
bool hasSidecarStems(const Track& track);

} // namespace crate
