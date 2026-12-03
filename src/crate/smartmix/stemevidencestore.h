#pragma once

#include <QHash>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QThreadPool>
#include <functional>
#include <optional>

#include "crate/smartmix/localrefiner.h"
#include "crate/stems/stemanalyzer.h"
#include "track/track_decl.h"

namespace crate {

/// The `stem-analysis/1` levels of the stems in a sidecar (STEM-D9), as
/// StemAnalyzer computes them from a separation, at the sidecar's rate:
/// what the decks play when they play the track's stems. None, with the
/// reason in `pError`, for a file that is not a sidecar. Decodes the whole
/// sidecar a block at a time: call it on a worker thread.
std::optional<StemAnalysis> analyzeStemSidecar(const QString& sidecarPath,
        QString* pError = nullptr);

/// The local stem evidence of the decks' tracks (plan ST7): for a track
/// whose stem sidecar is valid (StemSidecar::isValidFor()), the evidence of
/// its levels (analyzeStemSidecar()), worked out once on a worker thread of
/// its own and kept for the last Options::capacity tracks.
///
/// evidence() answers at once from what it keeps, and asks for what it
/// does not: `ready` says when a track's evidence, or its lack of one, is
/// known. A track is known by its file and its sidecar's last change, so
/// stems written again are analysed again.
///
/// Main thread.
class StemEvidenceStore : public QObject {
    Q_OBJECT
  public:
    struct Options {
        /// The analysis of a track's stems, on a worker thread: by default
        /// the sidecar beside its file when it is valid, none otherwise.
        std::function<std::optional<StemAnalysis>(const TrackPointer& pTrack)> analyze;
        /// What changes when the track's stems do: by default its
        /// sidecar's path and last change; empty without stems.
        std::function<QString(const TrackPointer& pTrack)> stemsKey;
        int capacity = 16;
    };

    explicit StemEvidenceStore(QObject* pParent = nullptr);
    explicit StemEvidenceStore(Options options, QObject* pParent = nullptr);
    ~StemEvidenceStore() override;

    /// The track's evidence if it is known; otherwise none, and it is asked
    /// for (`ready` follows).
    std::optional<StemEvidence> evidence(const TrackPointer& pTrack);
    /// Asks for the track's evidence ahead of its transition.
    void prefetch(const TrackPointer& pTrack);

    /// LocalRefiner on `plan` (the server's, with its menu) for the decks'
    /// tracks, with their evidence: none until both are known (they are
    /// asked for, and `ready` follows), or when the refinement cannot score.
    /// `stemActions`: both decks play their stems.
    std::optional<LocalRefiner::Result> refine(const TransitionPlan& plan,
            const TrackPointer& pOutgoing,
            qint64 outgoingDurationMs,
            const TrackPointer& pIncoming,
            qint64 incomingDurationMs,
            bool stemActions,
            std::optional<qint64> earliestStartMs = std::nullopt);

  signals:
    /// The evidence of the track at `location` is known: there is some, or
    /// the track has none.
    void ready(const QString& location);

  private:
    struct Entry {
        QString key;
        std::optional<StemEvidence> evidence;
    };

    void request(const TrackPointer& pTrack, const QString& key);
    void remember(const QString& location, const Entry& entry);

    const Options m_options;
    QThreadPool m_pool;
    /// By the track's location.
    QHash<QString, Entry> m_entries;
    /// Locations, least recently used first.
    QList<QString> m_order;
    /// Stems keys being analysed.
    QSet<QString> m_pending;
};

} // namespace crate
