#include "crate/smartmix/smartmixassist.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <algorithm>
#include <cmath>

#include "control/controlobject.h"
#include "crate/cratepreferences.h"
#include "crate/smartmix/stemevidencestore.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "moc_smartmixassist.cpp"
#include "track/track.h"
#include "util/logger.h"

namespace crate {

namespace {

const mixxx::Logger kLogger("crate::SmartMixAssist");

const ConfigKey kAutoDjEnabled(QStringLiteral("[AutoDJ]"), QStringLiteral("enabled"));
static_assert(CratePreferences::kMaximumAssistTransitionSeconds * 1000 <=
                PlanContext::kMaxPreferredDurationMs,
        "the assistant's longest transition is more than the server takes");
// The decks the assistant looks at
constexpr int kMaxDecks = 4;

double controlValue(const QString& group, const QString& item, double fallback = 0.0) {
    const ControlObject* pControl =
            ControlObject::getControl(ConfigKey(group, item), ControlFlag::NoWarnIfMissing);
    return pControl ? pControl->get() : fallback;
}

int deckCount() {
    return std::clamp(static_cast<int>(controlValue(
                              QStringLiteral("[App]"), QStringLiteral("num_decks"), 2.0)),
            0,
            kMaxDecks);
}

} // namespace

SmartMixAssist::SmartMixAssist(Options options, QObject* pParent)
        : QObject(pParent),
          m_options(std::move(options)),
          m_pPlayerInfo(m_options.pPlayerInfo ? m_options.pPlayerInfo : &PlayerInfo::instance()),
          m_pEnvironment(m_options.pEnvironment ? std::move(m_options.pEnvironment)
                                                : SmartMixEnvironment::engine(*m_pPlayerInfo)),
          m_pDirector(m_options.pDirector
                          ? std::move(m_options.pDirector)
                          : std::make_unique<SmartMixDirector>(*m_pPlayerInfo)) {
    if (m_options.mappable) {
        const auto button = [this](const QString& item, std::function<void()> action) {
            auto pButton = std::make_unique<ControlPushButton>(ConfigKey(kControlGroup, item));
            connect(pButton.get(),
                    &ControlObject::valueChanged,
                    this,
                    [action = std::move(action)](double value) {
                        if (value > 0) {
                            action();
                        }
                    });
            return pButton;
        };
        m_pPrepare = button(QStringLiteral("prepare"), [this] { prepare(); });
        m_pExecute = button(QStringLiteral("execute"), [this] { execute(); });
        m_pCancel = button(QStringLiteral("cancel"), [this] { cancel(); });
    }
    m_settleTimer.setSingleShot(true);
    m_settleTimer.setInterval(m_options.settleTime);
    connect(&m_settleTimer, &QTimer::timeout, this, &SmartMixAssist::refresh);
    connect(m_pDirector.get(), &SmartMixDirector::stateChanged, this, &SmartMixAssist::changed);
    connect(m_pDirector.get(),
            &SmartMixDirector::stateChanged,
            this,
            &SmartMixAssist::onDirectorStateChanged);
    if (m_options.pStemEvidence) {
        // The evidence of a deck's track came: the plan may be refined
        connect(m_options.pStemEvidence,
                &StemEvidenceStore::ready,
                this,
                &SmartMixAssist::refineLocally);
    }
    // Queued: the director emits it from inside its own tick or cancel()
    connect(m_pDirector.get(),
            &SmartMixDirector::finished,
            this,
            &SmartMixAssist::onDirectorFinished,
            Qt::QueuedConnection);
    if (m_options.pPreferences) {
        // Its plan's context changes: refresh() asks again
        connect(m_options.pPreferences,
                &CratePreferences::smartMixAssistTransitionChanged,
                this,
                &SmartMixAssist::scheduleRefresh);
    }
    connect(m_pPlayerInfo, &PlayerInfo::trackChanged, this, &SmartMixAssist::scheduleRefresh);
    connect(m_pPlayerInfo,
            &PlayerInfo::currentPlayingDeckChanged,
            this,
            &SmartMixAssist::scheduleRefresh);
    // The decks and Auto DJ may come after it: the first refresh looks again
    scheduleRefresh();
}

SmartMixAssist::~SmartMixAssist() {
    m_pDirector->disconnect(this);
    m_pDirector->cancel();
}

void SmartMixAssist::watchControls() {
    if (!m_pAutoDjEnabled && ControlObject::exists(kAutoDjEnabled)) {
        m_pAutoDjEnabled = std::make_unique<ControlProxy>(kAutoDjEnabled, this);
        m_pAutoDjEnabled->connectValueChanged(this, &SmartMixAssist::onAutoDjChanged);
    }
    for (int index = static_cast<int>(m_deckPlays.size()); index < deckCount(); ++index) {
        const ConfigKey play(PlayerManager::groupForDeck(index), QStringLiteral("play"));
        if (!ControlObject::exists(play)) {
            break;
        }
        auto* pPlay = new ControlProxy(play, this);
        pPlay->connectValueChanged(this, &SmartMixAssist::scheduleRefresh);
        m_deckPlays.append(pPlay);
    }
}

bool SmartMixAssist::autoDjOn() const {
    return controlValue(kAutoDjEnabled.group, kAutoDjEnabled.item) > 0.0;
}

SmartMixAssist::Status SmartMixAssist::status() const {
    switch (m_pDirector->state()) {
    case SmartMixDirector::State::Armed:
    case SmartMixDirector::State::Preparing:
        return m_pDirector->isHeld() ? Status::Prepared : Status::Executing;
    case SmartMixDirector::State::Running:
        return Status::Running;
    case SmartMixDirector::State::Idle:
    case SmartMixDirector::State::Completed:
    case SmartMixDirector::State::Cancelled:
    case SmartMixDirector::State::FellBack:
        break;
    }
    return autoDjOn() ? Status::AutoDj : m_base;
}

TrackPointer SmartMixAssist::outgoingTrack() const {
    return m_outgoing.isEmpty() ? TrackPointer() : m_pPlayerInfo->getTrackInfo(m_outgoing);
}

TrackPointer SmartMixAssist::incomingTrack() const {
    return m_incoming.isEmpty() ? TrackPointer() : m_pPlayerInfo->getTrackInfo(m_incoming);
}

QString SmartMixAssist::masterDeck() const {
    if (m_options.masterDeck) {
        return m_options.masterDeck();
    }
    const int deck = m_pPlayerInfo->getCurrentPlayingDeck();
    return deck >= 0 ? PlayerManager::groupForDeck(deck) : QString();
}

bool SmartMixAssist::deckPlays(const QString& group) const {
    return controlValue(group, QStringLiteral("play")) > 0.0;
}

double SmartMixAssist::durationMs(const QString& group) const {
    return controlValue(group, QStringLiteral("duration")) * 1000.0;
}

QString SmartMixAssist::incomingFor(const QString& master) const {
    const int decks = deckCount();
    int masterIndex = -1;
    for (int index = 0; index < decks; ++index) {
        if (PlayerManager::groupForDeck(index) == master) {
            masterIndex = index;
        }
    }
    if (masterIndex < 0) {
        return {};
    }
    // Its partner first: deck 1 with 2, 3 with 4
    QList<int> order{masterIndex ^ 1};
    for (int index = 0; index < decks; ++index) {
        if (index != masterIndex && index != (masterIndex ^ 1)) {
            order.append(index);
        }
    }
    for (const int index : std::as_const(order)) {
        if (index >= decks) {
            continue;
        }
        const QString group = PlayerManager::groupForDeck(index);
        if (m_pPlayerInfo->getTrackInfo(group) && !deckPlays(group)) {
            return group;
        }
    }
    return {};
}

bool SmartMixAssist::planFitsDecks() const {
    if (!m_plan) {
        return false;
    }
    const auto outgoing = crateTrackOn(m_outgoing);
    const auto incoming = crateTrackOn(m_incoming);
    return outgoing && incoming &&
            outgoing->entityUid.compare(m_plan->outgoingTrackEntityUid, Qt::CaseInsensitive) == 0 &&
            incoming->entityUid.compare(m_plan->incomingTrackEntityUid, Qt::CaseInsensitive) == 0;
}

std::optional<cache::TrackKey> SmartMixAssist::crateTrackOn(const QString& group) const {
    const TrackPointer pTrack = m_pPlayerInfo->getTrackInfo(group);
    if (!pTrack || !m_options.trackOfFile) {
        return std::nullopt;
    }
    return m_options.trackOfFile(pTrack->getLocation());
}

PlanContext SmartMixAssist::contextFor(const QString& serverId, const QStringList& decks) const {
    // v3 with its menu when the server offers them (plan F6b.PR1)
    PlanContext context = PlanContext::forServer(
            m_options.capabilitiesOf ? m_options.capabilitiesOf(serverId) : std::nullopt);
    // A planned transition, as Auto DJ's: `automatic=false` is a skip the
    // DJ asks for now, which the server plans as a short crossfade (350 ms
    // on the dev stack)
    context.automatic = true;
    context.assist = true;
    context.allowTempoAdjustment = true;
    // The handoff cuts the lows with the default EQ's measured knob
    context.allowBassHandoff = context.allowBassHandoff && m_options.defaultEqOn &&
            m_options.defaultEqOn(decks);
    if (m_options.pSetHistory) {
        context.setHistory = m_options.pSetHistory->entries();
    }
    // A DJ mixing by hand has no Auto DJ time: the assistant's own, 8 s by
    // default; long blends follow allowLongBeatmatch and the assist limits
    const int seconds = m_options.pPreferences
            ? m_options.pPreferences->smartMixAssistTransitionSeconds()
            : CratePreferences::kDefaultAssistTransitionSeconds;
    context.preferredDurationMs = seconds * 1000;
    return context;
}

void SmartMixAssist::scheduleRefresh() {
    if (!m_settleTimer.isActive()) {
        m_settleTimer.start();
    }
}

void SmartMixAssist::trackPlansChanged(const QString& serverId, const QString& entityUid) {
    if (m_pDirector->isActive() || serverId != m_serverId ||
            (m_edge.outgoingTrackEntityUid.compare(entityUid, Qt::CaseInsensitive) != 0 &&
                    m_edge.incomingTrackEntityUid.compare(entityUid, Qt::CaseInsensitive) !=
                            0)) {
        return;
    }
    kLogger.info() << "The plans of" << entityUid << "changed: asking again";
    // Without a plan the same edge is asked for again, and the answer of a
    // request on its way is not taken
    m_plan.reset();
    m_serverPlan.reset();
    m_localChanges.clear();
    refresh();
}

void SmartMixAssist::refresh() {
    watchControls();
    if (m_pDirector->isActive()) {
        // A transition is under way: its decks stay
        emit changed();
        return;
    }
    const auto keep = [this](Status status) {
        m_base = status;
        m_plan.reset();
        m_serverPlan.reset();
        m_localChanges.clear();
        m_problem.clear();
        m_edge = PlanEdge();
        m_serverId.clear();
        m_plannerVersion.clear();
        m_context = QJsonObject();
        ++m_request;
        emit changed();
    };
    if (autoDjOn()) {
        m_outgoing.clear();
        m_incoming.clear();
        keep(Status::AutoDj);
        return;
    }
    const QString master = masterDeck();
    m_outgoing = master;
    m_incoming = master.isEmpty() ? QString() : incomingFor(master);
    if (m_incoming.isEmpty()) {
        keep(Status::NoTransition);
        return;
    }
    const auto outgoing = crateTrackOn(m_outgoing);
    const auto incoming = crateTrackOn(m_incoming);
    if (!outgoing || !incoming || outgoing->serverId != incoming->serverId) {
        keep(Status::NotCrate);
        return;
    }
    PlanClient* pPlans =
            m_options.planClientFor ? m_options.planClientFor(outgoing->serverId) : nullptr;
    if (!pPlans) {
        keep(Status::NoServer);
        return;
    }
    const PlanEdge edge{outgoing->entityUid, incoming->entityUid, QString(), QString()};
    const PlanContext context = contextFor(outgoing->serverId, {m_outgoing, m_incoming});
    QJsonObject contextJson = context.toJson();
    // The set history changes no plan
    contextJson.remove(QStringLiteral("setHistory"));
    if (m_plan && m_serverId == outgoing->serverId &&
            m_edge.outgoingTrackEntityUid == edge.outgoingTrackEntityUid &&
            m_edge.incomingTrackEntityUid == edge.incomingTrackEntityUid &&
            m_plannerVersion == context.plannerVersion && m_context == contextJson) {
        // The same edge and context: its plan holds
        emit changed();
        return;
    }
    keep(Status::Requesting);
    m_edge = edge;
    m_serverId = outgoing->serverId;
    m_plannerVersion = context.plannerVersion;
    m_context = contextJson;
    if (const auto cached = pPlans->cachedPlan(edge, context)) {
        m_latencyMs = 0;
        setPlan(*cached);
        return;
    }
    const quint64 request = m_request;
    auto pClock = std::make_shared<QElapsedTimer>();
    pClock->start();
    kLogger.info() << "Asking for the plan" << m_outgoing << "->" << m_incoming;
    PlanFetch* pFetch = pPlans->requestPlans({edge}, context);
    connect(pFetch,
            &PlanFetch::finished,
            this,
            [this, request, pClock](const PlanResults& results) {
                if (request != m_request) {
                    return;
                }
                m_latencyMs = pClock->elapsed();
                if (results.plans.empty() || !results.plans.front().ok()) {
                    m_base = Status::NoPlan;
                    m_problem = results.plans.empty()
                            ? tr("The server sent no plan.")
                            : results.plans.front().error().message;
                    kLogger.warning() << "No plan:" << m_problem;
                    emit changed();
                    return;
                }
                setPlan(results.plans.front().value());
            });
}

void SmartMixAssist::setPlan(const TransitionPlan& plan) {
    m_serverPlan.reset();
    m_localChanges.clear();
    // The server's pick, or the next entry of its menu that fits
    QString problem;
    std::optional<TransitionPlan> playable =
            plan.playable(static_cast<qint64>(durationMs(m_outgoing)),
                    static_cast<qint64>(durationMs(m_incoming)),
                    &problem);
    if (!playable) {
        m_base = Status::NoPlan;
        m_problem = problem;
        kLogger.warning() << "The plan does not fit the tracks:" << problem;
    } else {
        m_base = Status::Ready;
        m_plan = std::move(playable);
        if (m_plan->candidateIndex != plan.candidateIndex) {
            kLogger.info() << "Candidate" << m_plan->candidateIndex
                           << "of the server's menu instead of its pick:" << problem;
        }
        kLogger.info() << "Plan" << toString(m_plan->mode) << m_plan->durationMs
                       << "ms, confidence" << m_plan->confidence;
        if (m_options.pSetHistory) {
            m_options.pSetHistory->prepare(
                    m_serverId, m_edge.outgoingTrackEntityUid, m_edge.incomingTrackEntityUid);
        }
        m_serverPlan = plan;
        refineLocally();
    }
    emit changed();
}

void SmartMixAssist::refineLocally() {
    if (!m_options.pStemEvidence || !m_serverPlan || !m_plan ||
            m_plan->source != TransitionPlan::Source::Server) {
        return;
    }
    // D15: a transition under way keeps its plan, unless the director is
    // still Armed and takes the refinement itself
    const bool armed = m_pDirector->state() == SmartMixDirector::State::Armed;
    if (m_pDirector->isActive() && !armed) {
        return;
    }
    const TrackPointer pOutgoing = outgoingTrack();
    const TrackPointer pIncoming = incomingTrack();
    if (!pOutgoing || !pIncoming) {
        return;
    }
    const bool stems = m_options.deckPlaysStems && m_options.deckPlaysStems(m_outgoing) &&
            m_options.deckPlaysStems(m_incoming);
    // No option the director could no longer start on time (STEM-G2
    // finding 1)
    std::optional<qint64> earliestStartMs;
    if (const auto positionMs = outgoingPositionMs()) {
        const double rate = controlValue(m_outgoing, QStringLiteral("rate_ratio"), 1.0);
        earliestStartMs = static_cast<qint64>(std::llround(*positionMs +
                SmartMixDirector::kMinRefinementLeadMs * (rate > 0.0 ? rate : 1.0)));
    }
    const auto result = m_options.pStemEvidence->refine(*m_serverPlan,
            pOutgoing,
            static_cast<qint64>(durationMs(m_outgoing)),
            pIncoming,
            static_cast<qint64>(durationMs(m_incoming)),
            stems,
            earliestStartMs);
    if (!result || !result->refined) {
        return;
    }
    if (armed && !m_pDirector->refine(result->plan)) {
        return;
    }
    kLogger.info() << "Local refinement:" << result->changes.join(QStringLiteral(", "))
                   << "- score" << result->serverScore << "->" << result->score;
    m_plan = result->plan;
    m_localChanges = result->changes;
    emit changed();
}

void SmartMixAssist::onDirectorStateChanged(SmartMixDirector::State state) {
    if (state != SmartMixDirector::State::Running || !m_pDirector->plan() ||
            !m_options.transitionStarted) {
        return;
    }
    if (const TrackPointer pIncoming = incomingTrack()) {
        m_options.transitionStarted(pIncoming, transitionSource(m_pDirector->plan()->source));
    }
}

std::optional<double> SmartMixAssist::outgoingPositionMs() const {
    if (m_outgoing.isEmpty()) {
        return std::nullopt;
    }
    return m_pEnvironment->enginePlayPosition(m_outgoing) * durationMs(m_outgoing);
}

double SmartMixAssist::incomingOwnRate() const {
    if (const auto before = m_pDirector->incomingRateBefore()) {
        return *before;
    }
    return controlValue(m_incoming, QStringLiteral("rate_ratio"), 1.0);
}

std::optional<double> SmartMixAssist::msToEntry() const {
    if (!m_plan || m_outgoing.isEmpty()) {
        return std::nullopt;
    }
    const double totalMs = durationMs(m_outgoing);
    const double positionMs = m_pEnvironment->enginePlayPosition(m_outgoing) * totalMs;
    const double rate = controlValue(m_outgoing, QStringLiteral("rate_ratio"), 1.0);
    return (SmartMixDirector::startAtMs(*m_plan, totalMs) - positionMs) / (rate > 0.0 ? rate : 1.0);
}

bool SmartMixAssist::canPrepare() const {
    const auto entry = msToEntry();
    return status() == Status::Ready && entry && *entry > 0.0;
}

bool SmartMixAssist::canExecute() const {
    return canPrepare() || status() == Status::Prepared;
}

bool SmartMixAssist::canCancel() const {
    return m_pDirector->isActive();
}

SmartMixDirector::Options SmartMixAssist::directorOptions() const {
    SmartMixDirector::Options options;
    // As in Auto DJ: on by default, off leaves the deck's own
    if (!m_options.pPreferences || m_options.pPreferences->smartMixKeylock()) {
        options.keylock = true;
    }
    return options;
}

bool SmartMixAssist::prepare() {
    if (!canPrepare()) {
        return false;
    }
    SmartMixDirector::Options options = directorOptions();
    options.holdStart = true;
    kLogger.info() << "Prepare" << m_outgoing << "->" << m_incoming;
    const bool prepared =
            m_pDirector->arm(m_outgoing, m_incoming, options) && m_pDirector->setPlan(*m_plan);
    emit changed();
    return prepared;
}

bool SmartMixAssist::execute() {
    bool executed = false;
    if (m_pDirector->isHeld()) {
        kLogger.info() << "Execute the prepared transition";
        executed = m_pDirector->release();
    } else if (canPrepare()) {
        kLogger.info() << "Execute" << m_outgoing << "->" << m_incoming;
        executed = m_pDirector->arm(m_outgoing, m_incoming, directorOptions()) &&
                m_pDirector->setPlan(*m_plan);
    } else {
        return false;
    }
    // Released, the director may stay in Preparing
    emit changed();
    return executed;
}

void SmartMixAssist::cancel() {
    if (m_pDirector->isActive()) {
        kLogger.info() << "Cancel";
        m_pDirector->cancel();
    }
}

void SmartMixAssist::onAutoDjChanged(double value) {
    if (value > 0.0 && m_pDirector->isActive()) {
        // Auto DJ's transitions come first
        kLogger.info() << "Auto DJ is on: the assistant's transition is cancelled";
        m_pDirector->cancel();
    }
    if (value > 0.0) {
        // Its plan goes at once
        refresh();
    } else {
        scheduleRefresh();
    }
}

void SmartMixAssist::onDirectorFinished() {
    const SmartMixDirector::Report& report = m_pDirector->report();
    kLogger.info() << "Transition ended:" << report.reason
                   << (report.mixed ? "mixed" : "not mixed") << "late" << report.lateMs << "ms";
    if (report.mixed && m_pDirector->plan() && m_options.pSetHistory) {
        m_options.pSetHistory->record(*m_pDirector->plan(), report.durationMs);
    }
    scheduleRefresh();
    emit changed();
}

} // namespace crate
