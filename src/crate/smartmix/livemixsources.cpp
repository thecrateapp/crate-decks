#include "crate/smartmix/livemixsources.h"

#include "control/controlobject.h"
#include "crate/grid/barlines.h"
#include "crate/smartmix/autodjsmartmixadapter.h"
#include "crate/smartmix/smartmixassist.h"
#include "crate/smartmix/smartmixdirector.h"
#include "mixer/playerinfo.h"
#include "track/track.h"

namespace crate {

namespace {

const ConfigKey kAutoDjEnabled(QStringLiteral("[AutoDJ]"), QStringLiteral("enabled"));

double deckValue(const QString& group, const QString& item, double fallback) {
    const ControlObject* pControl = ControlObject::getControl(
            ConfigKey(group, item), ControlFlag::NoWarnIfMissing);
    return pControl ? pControl->get() : fallback;
}

std::optional<widgets::PlanDeck> deckOf(
        const QString& group, double rate, PlayerInfo& playerInfo) {
    const TrackPointer pTrack = playerInfo.getTrackInfo(group);
    if (!pTrack) {
        return std::nullopt;
    }
    const double durationMs =
            1000.0 * deckValue(group, QStringLiteral("duration"), pTrack->getDuration());
    if (durationMs <= 0.0) {
        return std::nullopt;
    }
    return widgets::PlanDeck::fromTrack(group, pTrack, durationMs, rate);
}

std::optional<LiveMixInput> inputOf(LiveMixInput::Phase phase,
        const TransitionPlan& plan,
        const QString& outgoingGroup,
        const QString& incomingGroup,
        const SmartMixDirector& director,
        PlayerInfo& playerInfo) {
    // The director moves the incoming deck's rate: its own is the one it had
    const double incomingRate = director.isActive() && director.incomingRateBefore()
            ? *director.incomingRateBefore()
            : deckValue(incomingGroup, QStringLiteral("rate_ratio"), 1.0);
    const auto outgoing = deckOf(outgoingGroup,
            deckValue(outgoingGroup, QStringLiteral("rate_ratio"), 1.0),
            playerInfo);
    const auto incoming = deckOf(incomingGroup, incomingRate, playerInfo);
    if (!outgoing || !incoming) {
        return std::nullopt;
    }
    LiveMixInput input;
    input.phase = phase;
    input.plan = plan;
    input.outgoing = *outgoing;
    input.incoming = *incoming;
    input.outgoingDownbeat = grid::deckDownbeat(outgoingGroup);
    input.outgoingPositionMs = outgoing->durationMs *
            deckValue(outgoingGroup, QStringLiteral("playposition"), 0.0);
    if (phase == LiveMixInput::Phase::Running && director.report().durationMs > 0.0) {
        input.played = std::make_pair(
                director.report().startOutgoingMs, director.report().durationMs);
    }
    return input;
}

LiveMixInput::Phase phaseOf(SmartMixDirector::State state) {
    switch (state) {
    case SmartMixDirector::State::Running:
        return LiveMixInput::Phase::Running;
    case SmartMixDirector::State::Armed:
    case SmartMixDirector::State::Preparing:
        return LiveMixInput::Phase::Prepared;
    case SmartMixDirector::State::Idle:
    case SmartMixDirector::State::Completed:
    case SmartMixDirector::State::Cancelled:
    case SmartMixDirector::State::FellBack:
        break;
    }
    return LiveMixInput::Phase::Planned;
}

} // namespace

std::optional<LiveMixInput> readLiveMix(const SmartMixAssist* pAssist,
        const AutoDJSmartMixAdapter* pAutoDj,
        PlayerInfo& playerInfo) {
    if (ControlObject::exists(kAutoDjEnabled) && ControlObject::get(kAutoDjEnabled) > 0.0) {
        if (!pAutoDj) {
            return std::nullopt;
        }
        const auto edge = pAutoDj->upcomingEdge();
        if (!edge) {
            return std::nullopt;
        }
        return inputOf(phaseOf(edge->state),
                edge->plan,
                edge->fromGroup,
                edge->toGroup,
                *pAutoDj->director(),
                playerInfo);
    }
    if (!pAssist || !pAssist->plan() || !pAssist->planFitsDecks()) {
        return std::nullopt;
    }
    LiveMixInput::Phase phase = LiveMixInput::Phase::Planned;
    switch (pAssist->status()) {
    case SmartMixAssist::Status::Ready:
        break;
    case SmartMixAssist::Status::Prepared:
    case SmartMixAssist::Status::Executing:
        phase = LiveMixInput::Phase::Prepared;
        break;
    case SmartMixAssist::Status::Running:
        phase = LiveMixInput::Phase::Running;
        break;
    case SmartMixAssist::Status::NoServer:
    case SmartMixAssist::Status::NoTransition:
    case SmartMixAssist::Status::NotCrate:
    case SmartMixAssist::Status::Requesting:
    case SmartMixAssist::Status::NoPlan:
    case SmartMixAssist::Status::AutoDj:
        return std::nullopt;
    }
    return inputOf(phase,
            *pAssist->plan(),
            pAssist->outgoingGroup(),
            pAssist->incomingGroup(),
            *pAssist->director(),
            playerInfo);
}

} // namespace crate
