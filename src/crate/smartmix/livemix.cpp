#include "crate/smartmix/livemix.h"

#include <algorithm>

#include "crate/grid/barlines.h"
#include "moc_livemix.cpp"

namespace crate {

namespace {

QString numberKey(double value) {
    return QString::number(value, 'f', 3);
}

QStringList deckKey(const widgets::PlanDeck& deck) {
    QStringList key{deck.group,
            deck.title,
            numberKey(deck.durationMs),
            numberKey(deck.rate),
            QString::number(reinterpret_cast<quintptr>(deck.pBeats.get()))};
    for (const widgets::PlanTrackCue& cue : deck.cues) {
        key << QString::number(static_cast<int>(cue.type))
            << numberKey(cue.startMs.value_or(-1.0)) << numberKey(cue.endMs.value_or(-1.0));
    }
    return key;
}

/// Everything the layout depends on; the outgoing deck's position is not
QStringList keyOf(const LiveMixInput& input) {
    const TransitionPlan& plan = input.plan;
    QStringList key{QString::number(static_cast<int>(input.phase)),
            plan.outgoingTrackEntityUid,
            plan.incomingTrackEntityUid,
            QString::number(static_cast<int>(plan.mode)),
            QString::number(static_cast<int>(plan.bassHandoff)),
            numberKey(plan.handoffProgress),
            QString::number(plan.durationMs),
            QString::number(plan.outgoingCueMs),
            QString::number(plan.incomingCueMs),
            QString::number(plan.beatPhaseOffsetMs),
            numberKey(plan.incomingTempoRatio),
            QString::number(plan.candidateIndex),
            QString::number(static_cast<int>(plan.source))};
    if (input.played) {
        key << numberKey(input.played->first) << numberKey(input.played->second);
    }
    key << numberKey(input.outgoingDownbeat ? input.outgoingDownbeat->value() : -1.0);
    return key + deckKey(input.outgoing) + deckKey(input.incoming);
}

} // namespace

LiveMix::LiveMix(QObject* pParent)
        : QObject(pParent) {
    m_timer.setInterval(kTickMs);
    connect(&m_timer, &QTimer::timeout, this, &LiveMix::tick);
}

void LiveMix::setSource(Source source) {
    m_source = std::move(source);
    if (m_source) {
        m_timer.start();
    } else {
        m_timer.stop();
    }
    refresh();
}

void LiveMix::refresh() {
    const std::optional<LiveMixInput> input = m_source ? m_source() : std::nullopt;
    if (!input) {
        m_key.clear();
        if (m_snapshot) {
            m_snapshot.reset();
            m_model.clear();
            emit changed();
        }
        return;
    }
    const double rate = input->outgoing.rate > 0.0 ? input->outgoing.rate : 1.0;
    const bool moved = input->outgoingPositionMs != m_positionMs || rate != m_rate;
    m_positionMs = input->outgoingPositionMs;
    m_rate = rate;
    const QStringList key = keyOf(*input);
    if (!m_snapshot || key != m_key) {
        m_key = key;
        layOut(*input);
        emit changed();
    } else if (moved) {
        emit progressed();
    }
}

void LiveMix::layOut(const LiveMixInput& input) {
    m_model.setPlan(input.plan, input.outgoing, input.incoming);
    const double windowStart = m_model.windowStartMs();
    const double windowMs = m_model.windowEndMs() - windowStart;

    Snapshot snapshot;
    snapshot.phase = input.phase;
    snapshot.outgoingGroup = input.outgoing.group;
    snapshot.incomingGroup = input.incoming.group;
    snapshot.mode = input.plan.mode;
    snapshot.bassHandoff = input.plan.hasBassHandoff();
    snapshot.startMs = input.played ? input.played->first : windowStart;
    const double playedMs = input.played ? input.played->second : windowMs;
    snapshot.exitMs = snapshot.startMs + playedMs;
    snapshot.entryMs = static_cast<double>(input.plan.startIncomingCueMs());
    snapshot.incomingExitMs = m_model.incomingPositionAt(windowStart + playedMs);
    if (const auto& swap = m_model.bassSwap(); swap && windowMs > 0.0) {
        // Where in the transition the basses cross, on what is played
        const double into = (swap->atMs - windowStart) * playedMs / windowMs;
        snapshot.bassSwapMs = snapshot.startMs + into;
        snapshot.incomingBassSwapMs = m_model.incomingPositionAt(windowStart + into);
    }
    // The bar the outgoing deck's phrase rule counts there; none without a
    // downbeat to count from
    if (const mixxx::BeatsPointer& pBeats = input.outgoing.pBeats;
            pBeats && input.outgoingDownbeat) {
        // The slack takes a start on the beat that lands just before it
        const double frame = (snapshot.startMs + grid::kDownbeatToleranceMs) *
                pBeats->getSampleRate().toDouble() / 1000.0;
        if (const auto position = grid::phrasePositionAt(
                    *pBeats, *input.outgoingDownbeat, mixxx::audio::FramePos(frame))) {
            snapshot.entryBar = position->bar;
        }
    }
    snapshot.entryOnIntroCue = m_model.entryOnIntroCue();
    m_snapshot = snapshot;
}

std::optional<LiveMix::Progress> LiveMix::progress() const {
    if (!m_snapshot) {
        return std::nullopt;
    }
    Progress progress;
    progress.running = m_snapshot->phase == LiveMixInput::Phase::Running;
    const double target = progress.running ? m_snapshot->exitMs : m_snapshot->startMs;
    const double from = progress.running ? m_snapshot->startMs : 0.0;
    progress.msLeft = std::max(0.0, target - m_positionMs) / m_rate;
    progress.fraction = target > from
            ? std::clamp((m_positionMs - from) / (target - from), 0.0, 1.0)
            : 1.0;
    return progress;
}

} // namespace crate
