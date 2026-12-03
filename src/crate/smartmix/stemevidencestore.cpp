#include "crate/smartmix/stemevidencestore.h"

#include <QDateTime>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <vector>

#include "crate/stems/stemsidecar.h"
#include "moc_stemevidencestore.cpp"
#include "track/track.h"
#include "util/logger.h"

namespace crate {

namespace {

const mixxx::Logger kLogger("StemEvidenceStore");

/// Frames read from a sidecar at a time: about 1.5 s.
constexpr SINT kBlockFrames = 65536;

bool fail(QString* pError, const QString& error) {
    if (pError) {
        *pError = error;
    }
    return false;
}

QString defaultStemsKey(const TrackPointer& pTrack) {
    const QFileInfo sidecar(StemSidecar::pathFor(pTrack->getLocation()));
    if (!sidecar.exists()) {
        return {};
    }
    return sidecar.filePath() + QLatin1Char('@') +
            QString::number(sidecar.lastModified().toMSecsSinceEpoch());
}

std::optional<StemAnalysis> defaultAnalyze(const TrackPointer& pTrack) {
    const QString sidecarPath = StemSidecar::pathFor(pTrack->getLocation());
    QString error;
    if (!StemSidecar::isValidFor(pTrack, sidecarPath, &error)) {
        kLogger.info() << "No local stem evidence for" << pTrack->getLocation() << "-" << error;
        return std::nullopt;
    }
    std::optional<StemAnalysis> analysis = analyzeStemSidecar(sidecarPath, &error);
    if (!analysis) {
        kLogger.warning() << "Cannot analyse the stems of" << pTrack->getLocation() << "-"
                          << error;
    }
    return analysis;
}

} // namespace

std::optional<StemAnalysis> analyzeStemSidecar(const QString& sidecarPath, QString* pError) {
    StemSidecarReader reader;
    if (!reader.open(sidecarPath, pError)) {
        return std::nullopt;
    }
    StemAnalyzer analyzer(reader.sampleRate());
    StemSeparationSource source;
    source.originalSampleRate = reader.sampleRate();
    source.originalChannelCount = 2;
    source.originalFrames = reader.frames();
    source.frames = reader.frames();
    source.stemSampleRate = reader.sampleRate();
    if (!analyzer.begin(source, pError)) {
        return std::nullopt;
    }
    std::vector<float> interleaved;
    std::vector<float> planar;
    SINT first = 0;
    while (first < reader.frames()) {
        if (!reader.read(kBlockFrames, &interleaved, pError)) {
            return std::nullopt;
        }
        const SINT count = static_cast<SINT>(interleaved.size()) / StemSidecar::kChannels;
        if (count <= 0) {
            break;
        }
        // The analyzer takes the separator's rows: each channel of each
        // stem in a row of its own
        planar.resize(interleaved.size());
        for (int channel = 0; channel < StemSidecar::kChannels; ++channel) {
            for (SINT frame = 0; frame < count; ++frame) {
                planar[static_cast<std::size_t>(channel * count + frame)] =
                        interleaved[static_cast<std::size_t>(
                                frame * StemSidecar::kChannels + channel)];
            }
        }
        if (!analyzer.write(first, count, planar, pError)) {
            return std::nullopt;
        }
        first += count;
    }
    if (first != reader.frames()) {
        fail(pError, QStringLiteral("The sidecar ends early"));
        return std::nullopt;
    }
    return analyzer.finish(QString());
}

StemEvidenceStore::StemEvidenceStore(QObject* pParent)
        : StemEvidenceStore(Options(), pParent) {
}

StemEvidenceStore::StemEvidenceStore(Options options, QObject* pParent)
        : QObject(pParent),
          m_options(std::move(options)) {
    m_pool.setMaxThreadCount(1);
}

StemEvidenceStore::~StemEvidenceStore() {
    m_pool.clear();
    m_pool.waitForDone();
}

std::optional<StemEvidence> StemEvidenceStore::evidence(const TrackPointer& pTrack) {
    if (!pTrack) {
        return std::nullopt;
    }
    const QString key =
            m_options.stemsKey ? m_options.stemsKey(pTrack) : defaultStemsKey(pTrack);
    if (key.isEmpty()) {
        return std::nullopt;
    }
    const QString location = pTrack->getLocation();
    const auto entry = m_entries.constFind(location);
    if (entry != m_entries.constEnd() && entry->key == key) {
        m_order.removeOne(location);
        m_order.append(location);
        return entry->evidence;
    }
    request(pTrack, key);
    return std::nullopt;
}

void StemEvidenceStore::prefetch(const TrackPointer& pTrack) {
    evidence(pTrack);
}

std::optional<LocalRefiner::Result> StemEvidenceStore::refine(const TransitionPlan& plan,
        const TrackPointer& pOutgoing,
        qint64 outgoingDurationMs,
        const TrackPointer& pIncoming,
        qint64 incomingDurationMs,
        bool stemActions,
        std::optional<qint64> earliestStartMs) {
    if (plan.candidates.empty()) {
        // Nothing to choose from: its evidence is not even needed
        return std::nullopt;
    }
    LocalRefiner::Input input;
    input.plan = plan;
    input.outgoingDurationMs = outgoingDurationMs;
    input.incomingDurationMs = incomingDurationMs;
    // Both are asked for at once
    input.outgoing = evidence(pOutgoing);
    input.incoming = evidence(pIncoming);
    input.stemActions = stemActions;
    input.earliestStartMs = earliestStartMs;
    if (!input.outgoing || !input.incoming) {
        return std::nullopt;
    }
    return LocalRefiner::refine(input);
}

void StemEvidenceStore::request(const TrackPointer& pTrack, const QString& key) {
    if (m_pending.contains(key)) {
        return;
    }
    m_pending.insert(key);
    const QString location = pTrack->getLocation();
    const auto analyze = m_options.analyze ? m_options.analyze : defaultAnalyze;
    auto* pWatcher = new QFutureWatcher<std::optional<StemEvidence>>(this);
    connect(pWatcher,
            &QFutureWatcherBase::finished,
            this,
            [this, pWatcher, location, key] {
                pWatcher->deleteLater();
                m_pending.remove(key);
                remember(location, Entry{key, pWatcher->result()});
                emit ready(location);
            });
    pWatcher->setFuture(QtConcurrent::run(&m_pool,
            [analyze, pTrack]() -> std::optional<StemEvidence> {
                const std::optional<StemAnalysis> analysis = analyze(pTrack);
                if (!analysis) {
                    return std::nullopt;
                }
                return StemEvidence::fromAnalysis(*analysis);
            }));
}

void StemEvidenceStore::remember(const QString& location, const Entry& entry) {
    m_entries.insert(location, entry);
    m_order.removeOne(location);
    m_order.append(location);
    while (m_order.size() > std::max(1, m_options.capacity)) {
        m_entries.remove(m_order.takeFirst());
    }
}

} // namespace crate
