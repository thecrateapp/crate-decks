#include "crate/stems/stemreload.h"

#include <QFileInfo>
#include <QTimer>
#include <cmath>

#include "control/controlobject.h"
#include "control/controlproxy.h"
#include "crate/stems/stemsidecar.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "moc_stemreload.cpp"
#include "track/track.h"
#include "util/logger.h"

namespace crate {

namespace {

const mixxx::Logger kLogger("crate::StemReload");

/// `playposition` this close to where the deck was is already there.
constexpr double kPositionTolerance = 1e-9;
/// How long a reload waits for the engine's start when there is none to
/// wait for.
constexpr int kWatchMs = 2000;

QString canonical(const QString& path) {
    const QFileInfo info(path);
    const QString resolved = info.canonicalFilePath();
    return resolved.isEmpty() ? info.absoluteFilePath() : resolved;
}

double control(const QString& group, const char* key) {
    return ControlObject::get(ConfigKey(group, QLatin1String(key)));
}

} // namespace

StemReload::StemReload(Options options, QObject* parent)
        : QObject(parent),
          m_options(std::move(options)) {
    if (m_options.pPlayerInfo) {
        connect(m_options.pPlayerInfo,
                &PlayerInfo::trackChanged,
                this,
                &StemReload::onTrackChanged);
    }
}

void StemReload::onStemsReady(const QString& sidecarPath) {
    if (!m_options.load || !m_options.pPlayerInfo) {
        return;
    }
    QStringList decks;
    if (m_options.decks) {
        decks = m_options.decks();
    } else {
        const int count = static_cast<int>(ControlObject::get(ConfigKey(
                QStringLiteral("[App]"), QStringLiteral("num_decks"))));
        for (int deck = 0; deck < count; ++deck) {
            decks.append(PlayerManager::groupForDeck(deck));
        }
    }
    const QString sidecar = canonical(sidecarPath);
    for (const QString& group : std::as_const(decks)) {
        const TrackPointer pTrack = m_options.pPlayerInfo->getTrackInfo(group);
        if (!pTrack || canonical(StemSidecar::pathFor(pTrack->getLocation())) != sidecar) {
            continue;
        }
        if (control(group, "stem_count") > 0 || m_reloading.contains(group)) {
            continue;
        }
        if (control(group, "play") > 0) {
            // Never under a playing deck: its next load plays the stems
            kLogger.info() << group << "plays: its stems apply on the next load";
            continue;
        }
        kLogger.info() << group << "loads its track again with stems";
        m_reloading.insert(group, Reload{pTrack, control(group, "playposition"), nullptr});
        m_options.load(pTrack, group);
    }
}

void StemReload::onTrackChanged(
        const QString& group, TrackPointer pNewTrack, TrackPointer /*pOldTrack*/) {
    const auto it = m_reloading.find(group);
    if (it == m_reloading.end() || !pNewTrack || it->pPosition) {
        // Not reloading, the unload before the load, or already watching
        return;
    }
    if (pNewTrack != it->pTrack) {
        // Another track came in the meantime
        m_reloading.erase(it);
        return;
    }
    // The engine publishes the track's start (its cue) after the load; until
    // then `playposition` holds where the deck was, and setting the same
    // value seeks nowhere. So the deck goes back once the start is there.
    it->pPosition = std::make_shared<ControlProxy>(group, QStringLiteral("playposition"));
    it->pPosition->connectValueChanged(this, [this, group](double) {
        seekBack(group);
    });
    if (std::abs(it->pPosition->get() - it->position) > kPositionTolerance) {
        seekBack(group);
        return;
    }
    // At the cue already: nothing comes, and nothing needs to
    QTimer::singleShot(kWatchMs, this, [this, group, pTrack = it->pTrack] {
        const auto pending = m_reloading.constFind(group);
        if (pending != m_reloading.constEnd() && pending->pTrack == pTrack) {
            m_reloading.remove(group);
        }
    });
}

void StemReload::seekBack(const QString& group) {
    const auto it = m_reloading.find(group);
    if (it == m_reloading.end() || !it->pPosition) {
        return;
    }
    const double position = it->position;
    // Keep the proxy alive until this slot returns
    const std::shared_ptr<ControlProxy> pPosition = it->pPosition;
    m_reloading.erase(it);
    if (control(group, "play") > 0) {
        // The DJ played it from the start already
        return;
    }
    kLogger.info() << group << "plays its stems from" << position;
    pPosition->set(position);
}

} // namespace crate
