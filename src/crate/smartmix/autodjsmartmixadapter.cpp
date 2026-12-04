#include "crate/smartmix/autodjsmartmixadapter.h"

#include <QFutureWatcher>
#include <QJsonDocument>
#include <QtConcurrentRun>
#include <algorithm>
#include <cmath>
#include <utility>

#include "control/controlobject.h"
#include "crate/cratepreferences.h"
#include "crate/crateservers.h"
#include "crate/library/crateprefetcher.h"
#include "crate/smartmix/stemevidencestore.h"
#include "library/dao/playlistdao.h"
#include "mixer/playerinfo.h"
#include "moc_autodjsmartmixadapter.cpp"
#include "track/track.h"
#include "util/db/dbconnectionpooled.h"
#include "util/db/dbconnectionpooler.h"
#include "util/fpclassify.h"
#include "util/logger.h"

namespace crate {

namespace {

const mixxx::Logger kLogger("crate::AutoDJSmartMixAdapter");

// Auto DJ's settings and controls (autodjprocessor.cpp)
const QString kAutoDjPreferenceGroup = QStringLiteral("[Auto DJ]");
const QString kAutoDjControlGroup = QStringLiteral("[AutoDJ]");
constexpr int kAutoDjDefaultTransitionSeconds = 10;
// EngineChannel::ChannelOrientation, as [ChannelN],orientation holds it
constexpr int kOrientationLeft = 0;
constexpr int kOrientationRight = 2;
// The decks Auto DJ may use
constexpr int kMaxDecks = 8;
// The track on air and the next two in the queue: two edges
constexpr int kQueuePlaces = 2;

QString deckGroup(int index) {
    return QStringLiteral("[Channel%1]").arg(index);
}

std::optional<double> deckControl(const QString& group, const QString& item) {
    const ControlObject* pControl = ControlObject::getControl(
            ConfigKey(group, item), ControlFlag::NoWarnIfMissing);
    if (!pControl) {
        return std::nullopt;
    }
    return pControl->get();
}

qint64 deckDurationMs(const QString& group) {
    return static_cast<qint64>(
            std::llround(deckControl(group, QStringLiteral("duration")).value_or(0.0) * 1000.0));
}

/// The deck's tempo against its track's: Auto DJ's seconds are the track's
/// over it.
double deckRate(const QString& group) {
    const double rate = deckControl(group, QStringLiteral("rate_ratio")).value_or(1.0);
    return rate > 0.0 ? rate : 1.0;
}

double deckPositionMs(const QString& group) {
    return deckControl(group, QStringLiteral("playposition")).value_or(0.0) *
            static_cast<double>(deckDurationMs(group));
}

} // namespace

bool smartMixOffered(const QList<QByteArray>& capabilitiesJsons) {
    return std::any_of(capabilitiesJsons.cbegin(),
            capabilitiesJsons.cend(),
            [](const QByteArray& json) {
                const Result<Capabilities> capabilities =
                        Capabilities::fromJson(QJsonDocument::fromJson(json));
                return capabilities.ok() && capabilities.value().has(DecksFeature::Beatmatch);
            });
}

bool autoDjSmartMixOffered() {
    const CrateServers* pServers = CrateServers::instance();
    if (!pServers) {
        return false;
    }
    QList<QByteArray> answers;
    const QList<Session*> sessions = pServers->sessions();
    for (const Session* pSession : sessions) {
        answers.append(pServers->lastCapabilities(pSession->profile().id));
    }
    return smartMixOffered(answers);
}

AutoDJSmartMixAdapter::AutoDJSmartMixAdapter(Options options, QObject* pParent)
        : QObject(pParent),
          m_options(std::move(options)),
          m_pPlayerInfo(m_options.pPlayerInfo ? m_options.pPlayerInfo : &PlayerInfo::instance()),
          m_pDirector(m_options.pDirector
                          ? std::move(m_options.pDirector)
                          : std::make_unique<SmartMixDirector>(*m_pPlayerInfo)) {
    m_pool.setMaxThreadCount(1);
    m_settleTimer.setSingleShot(true);
    m_settleTimer.setInterval(m_options.settleTime);
    connect(&m_settleTimer, &QTimer::timeout, this, &AutoDJSmartMixAdapter::refresh);
    // Queued: the director emits it from inside its own tick or cancel().
    connect(m_pDirector.get(),
            &SmartMixDirector::finished,
            this,
            &AutoDJSmartMixAdapter::onDirectorFinished,
            Qt::QueuedConnection);
    connect(m_pDirector.get(),
            &SmartMixDirector::stateChanged,
            this,
            &AutoDJSmartMixAdapter::onDirectorStateChanged);
    if (m_options.pStemEvidence) {
        // The evidence of a deck's track came: the armed plan may be refined,
        // and a handover not made yet is placed again for the refined plan
        connect(m_options.pStemEvidence, &StemEvidenceStore::ready, this, [this] {
            refineArmed();
            if (m_pProcessor && !m_pDirector->isActive()) {
                m_pProcessor->transitionLeadChanged();
            }
        });
    }
    if (PlaylistDAO* pDao = m_options.pPlaylistDao) {
        connect(pDao, &PlaylistDAO::tracksAdded, this, &AutoDJSmartMixAdapter::scheduleRefresh);
        connect(pDao, &PlaylistDAO::tracksMoved, this, &AutoDJSmartMixAdapter::scheduleRefresh);
        connect(pDao, &PlaylistDAO::tracksRemoved, this, &AutoDJSmartMixAdapter::scheduleRefresh);
        connect(pDao,
                &PlaylistDAO::playlistContentChanged,
                this,
                &AutoDJSmartMixAdapter::scheduleRefresh);
    }
    connect(m_pPlayerInfo,
            &PlayerInfo::trackChanged,
            this,
            &AutoDJSmartMixAdapter::scheduleRefresh);
    if (m_options.install) {
        m_installed = true;
        AutoDJProcessor::setTransitionDirector(this);
    }
}

AutoDJSmartMixAdapter::~AutoDJSmartMixAdapter() {
    if (m_installed) {
        AutoDJProcessor::setTransitionDirector(nullptr);
    }
    m_pDirector->disconnect(this);
    m_pDirector->cancel();
    m_pool.waitForDone();
}

bool AutoDJSmartMixAdapter::autoDjInSmartMix() const {
    const auto enabled = deckControl(kAutoDjControlGroup, QStringLiteral("enabled"));
    return enabled.value_or(0.0) > 0.0 && m_options.pConfig &&
            m_options.pConfig->getValue(
                    ConfigKey(kAutoDjPreferenceGroup, QStringLiteral("TransitionMode")),
                    static_cast<int>(AutoDJProcessor::TransitionMode::FullIntroOutro)) ==
            static_cast<int>(AutoDJProcessor::TransitionMode::CrateSmartMix);
}

QStringList AutoDJSmartMixAdapter::autoDjDecks() const {
    QString left;
    QString right;
    for (int index = 1; index <= kMaxDecks; ++index) {
        const QString group = deckGroup(index);
        const auto orientation = deckControl(group, QStringLiteral("orientation"));
        if (!orientation) {
            break;
        }
        const int side = static_cast<int>(*orientation);
        if (left.isEmpty() && side == kOrientationLeft) {
            left = group;
        } else if (right.isEmpty() && side == kOrientationRight) {
            right = group;
        }
    }
    if (left.isEmpty() || right.isEmpty()) {
        return {};
    }
    return {left, right};
}

std::optional<AutoDJSmartMixAdapter::Edge> AutoDJSmartMixAdapter::upcomingEdge() const {
    if (!autoDjInSmartMix()) {
        return std::nullopt;
    }
    if (m_pDirector->isActive() && m_pDirector->plan()) {
        if (!decksHold(*m_pDirector->plan(), m_fromGroup, m_toGroup)) {
            return std::nullopt;
        }
        return Edge{m_fromGroup, m_toGroup, *m_pDirector->plan(), m_pDirector->state()};
    }
    const QStringList decks = autoDjDecks();
    if (decks.size() != 2) {
        return std::nullopt;
    }
    const bool firstPlays = deckControl(decks[0], QStringLiteral("play")).value_or(0.0) > 0.0;
    const bool secondPlays = deckControl(decks[1], QStringLiteral("play")).value_or(0.0) > 0.0;
    if (firstPlays == secondPlays) {
        return std::nullopt;
    }
    const QString from = firstPlays ? decks[0] : decks[1];
    const QString to = firstPlays ? decks[1] : decks[0];
    const auto durationMs = [](const QString& group) {
        return static_cast<qint64>(std::llround(
                deckControl(group, QStringLiteral("duration")).value_or(0.0) *
                1000.0));
    };
    const auto outgoing = crateTrackOn(from);
    const auto incoming = crateTrackOn(to);
    if (!outgoing || !incoming) {
        return std::nullopt;
    }
    const QString key = QStringList{from,
            to,
            outgoing->serverId,
            outgoing->entityUid,
            incoming->entityUid,
            QString::number(durationMs(from)),
            QString::number(durationMs(to))}
                                .join(u'|');
    if (key != m_upcomingKey || !m_upcomingAge.isValid() ||
            m_upcomingAge.hasExpired(kUpcomingEdgeMs)) {
        m_upcomingKey = key;
        m_upcomingAge.start();
        m_upcoming.reset();
        if (const auto cached = cachedPlanFor(from, to)) {
            if (const auto playable = cached->playable(durationMs(from), durationMs(to))) {
                m_upcoming = Edge{from, to, *playable, SmartMixDirector::State::Idle};
            }
        }
    }
    return m_upcoming;
}

bool AutoDJSmartMixAdapter::decksHold(const TransitionPlan& plan,
        const QString& fromGroup,
        const QString& toGroup) const {
    const auto outgoing = crateTrackOn(fromGroup);
    const auto incoming = crateTrackOn(toGroup);
    return outgoing && incoming &&
            outgoing->entityUid.compare(plan.outgoingTrackEntityUid, Qt::CaseInsensitive) == 0 &&
            incoming->entityUid.compare(plan.incomingTrackEntityUid, Qt::CaseInsensitive) == 0;
}

TrackPointer AutoDJSmartMixAdapter::trackOn(const QString& group) const {
    return m_pPlayerInfo->getTrackInfo(group);
}

std::optional<cache::TrackKey> AutoDJSmartMixAdapter::crateTrackOn(const QString& group) const {
    const TrackPointer pTrack = trackOn(group);
    if (!pTrack || !m_options.trackOfFile) {
        return std::nullopt;
    }
    return m_options.trackOfFile(pTrack->getLocation());
}

PlanContext AutoDJSmartMixAdapter::contextFor(const QString& serverId) const {
    return buildContext(serverId, true);
}

PlanContext AutoDJSmartMixAdapter::buildContext(const QString& serverId, bool report) const {
    PlanContext context = PlanContext::forServer(
            m_options.capabilitiesOf ? m_options.capabilitiesOf(serverId) : std::nullopt);
    context.automatic = true;
    context.allowTempoAdjustment = true;
    // The handoff cuts the lows with the default EQ's measured knob
    const QStringList decks = autoDjDecks();
    const bool defaultEq = m_options.defaultEqOn && m_options.defaultEqOn(decks);
    const bool serverBassHandoff = context.allowBassHandoff;
    context.allowBassHandoff = serverBassHandoff && defaultEq;
    if (report) {
        kLogger.info() << "Plan context:" << context.plannerVersion << "- beatmatch"
                       << context.allowBeatmatch << "- bass handoff" << context.allowBassHandoff
                       << "(server" << serverBassHandoff << ", default EQ on" << decks << defaultEq
                       << ") - long beatmatch" << context.allowLongBeatmatch << "- menu"
                       << context.localRefinement;
    }
    if (m_options.pSetHistory) {
        context.setHistory = m_options.pSetHistory->entries();
    }
    // Auto DJ's own transition time; 0 (the server's own) for the pause of
    // a negative one
    const int seconds = m_options.pConfig
            ? m_options.pConfig->getValue(
                      ConfigKey(kAutoDjPreferenceGroup, QStringLiteral("Transition")),
                      kAutoDjDefaultTransitionSeconds)
            : kAutoDjDefaultTransitionSeconds;
    const TransitionPlanLimits limits = m_limits.value(serverId);
    const qint64 maxMs = std::min<qint64>(limits.maxTransitionMs, kMaxPreferredDurationMs);
    context.preferredDurationMs =
            static_cast<int>(std::clamp<qint64>(qint64{std::max(seconds, 0)} * 1000, 0, maxMs));
    return context;
}

SmartMixDirector::Options AutoDJSmartMixAdapter::directorOptions() const {
    SmartMixDirector::Options options;
    // On by default (Diego, 2026-11-15); off leaves the deck's own
    if (!m_options.pPreferences || m_options.pPreferences->smartMixKeylock()) {
        options.keylock = true;
    }
    return options;
}

bool AutoDJSmartMixAdapter::startTransition(AutoDJProcessor* pProcessor,
        const QString& fromGroup,
        const QString& toGroup) {
    m_pProcessor = pProcessor;
    ++m_transition;
    const auto outgoing = crateTrackOn(fromGroup);
    const auto incoming = crateTrackOn(toGroup);
    if (!outgoing || !incoming || outgoing->serverId != incoming->serverId) {
        kLogger.info() << "Not two tracks of one Crate server:" << fromGroup << "->" << toGroup
                       << "is Auto DJ's own";
        return false;
    }
    const QString serverId = outgoing->serverId;
    PlanClient* pPlans = m_options.planClientFor ? m_options.planClientFor(serverId) : nullptr;
    if (!pPlans) {
        kLogger.info() << "No plans from" << serverId << "- the transition is Auto DJ's own";
        return false;
    }
    // Armed before the plan is asked for: its deadline counts from here.
    if (!m_pDirector->arm(fromGroup, toGroup, directorOptions())) {
        kLogger.info() << "The director cannot take" << fromGroup << "->" << toGroup;
        return false;
    }
    m_fromGroup = fromGroup;
    m_toGroup = toGroup;
    m_serverPlan.reset();
    const PlanEdge edge{outgoing->entityUid, incoming->entityUid, QString(), QString()};
    const PlanContext context = contextFor(serverId);
    if (m_options.pSetHistory) {
        m_options.pSetHistory->prepare(serverId, outgoing->entityUid, incoming->entityUid);
    }
    if (const auto plan = pPlans->cachedPlan(edge, context)) {
        noteLimits(serverId, *plan);
        handPlan(*plan);
        return true;
    }
    const quint64 transition = m_transition;
    PlanFetch* pFetch = pPlans->requestPlans({edge}, context);
    connect(pFetch,
            &PlanFetch::finished,
            this,
            [this, transition, serverId](const PlanResults& results) {
                if (transition != m_transition ||
                        m_pDirector->state() != SmartMixDirector::State::Armed) {
                    return;
                }
                if (results.plans.empty() || !results.plans.front().ok()) {
                    // The director falls back at its deadline
                    kLogger.warning() << "No plan for the transition";
                    return;
                }
                const TransitionPlan& plan = results.plans.front().value();
                noteLimits(serverId, plan);
                handPlan(plan);
            });
    return true;
}

double AutoDJSmartMixAdapter::leadSecondsFor(const TransitionPlan& plan,
        qint64 outgoingDurationMs,
        qint64 incomingDurationMs,
        double fadeBeginSecond,
        double outgoingRate) {
    const std::optional<TransitionPlan> playable =
            plan.playable(outgoingDurationMs, incomingDurationMs);
    if (!playable || !util_isfinite(fadeBeginSecond)) {
        return kMinLeadSeconds;
    }
    // Auto DJ's seconds are the deck's real time: the track's over its rate
    // (STEM-G2 finding 2)
    const double rate = outgoingRate > 0.0 ? outgoingRate : 1.0;
    const double startSecond =
            SmartMixDirector::startAtMs(*playable, static_cast<double>(outgoingDurationMs)) /
            1000.0 / rate;
    const double needed = fadeBeginSecond - startSecond +
            SmartMixDirector::kPrepareLeadMs / 1000.0 + kLeadMarginSeconds;
    return std::clamp(needed, kMinLeadSeconds, kMaxLeadSeconds);
}

std::optional<TransitionPlan> AutoDJSmartMixAdapter::cachedPlanFor(
        const QString& fromGroup, const QString& toGroup) const {
    const auto outgoing = crateTrackOn(fromGroup);
    const auto incoming = crateTrackOn(toGroup);
    if (!outgoing || !incoming || outgoing->serverId != incoming->serverId) {
        return std::nullopt;
    }
    PlanClient* pPlans =
            m_options.planClientFor ? m_options.planClientFor(outgoing->serverId) : nullptr;
    if (!pPlans) {
        return std::nullopt;
    }
    const PlanEdge edge{outgoing->entityUid, incoming->entityUid, QString(), QString()};
    return pPlans->cachedPlan(edge, buildContext(outgoing->serverId, false));
}

double AutoDJSmartMixAdapter::transitionLeadSeconds(AutoDJProcessor* pProcessor,
        const QString& fromGroup,
        const QString& toGroup,
        double fadeBeginSecond) {
    m_pProcessor = pProcessor;
    const std::optional<TransitionPlan> plan = cachedPlanFor(fromGroup, toGroup);
    m_leadPending = !plan.has_value();
    if (!plan) {
        return kMinLeadSeconds;
    }
    const double rate = deckRate(fromGroup);
    double lead = leadSecondsFor(
            *plan, deckDurationMs(fromGroup), deckDurationMs(toGroup), fadeBeginSecond, rate);
    if (const auto refinement = refineFor(fromGroup, toGroup, *plan);
            refinement && refinement->refined) {
        // The refined plan may mix earlier than the server's: the handover
        // is placed for it, so its start is met on time (STEM-G2 finding 1)
        lead = std::max(lead,
                leadSecondsFor(refinement->plan,
                        deckDurationMs(fromGroup),
                        deckDurationMs(toGroup),
                        fadeBeginSecond,
                        rate));
    }
    kLogger.info() << "Handover lead" << lead << "s for" << fromGroup << "->" << toGroup
                   << "(Auto DJ's fade at" << fadeBeginSecond << "s)";
    return lead;
}

bool AutoDJSmartMixAdapter::fadeNow() {
    if (m_pDirector->state() == SmartMixDirector::State::Running ||
            (!m_pDirector->isActive() && m_pDirector->report().mixed)) {
        // It plays already: "Fade now" changes nothing
        return true;
    }
    // Never started early (Diego, 2026-11-15): Auto DJ fades now itself
    ++m_transition;
    m_pDirector->cancel();
    return false;
}

void AutoDJSmartMixAdapter::cancelTransition() {
    ++m_transition;
    m_pDirector->cancel();
}

void AutoDJSmartMixAdapter::onDirectorFinished() {
    if (m_pDirector->isActive()) {
        // Another transition began meanwhile
        return;
    }
    const SmartMixDirector::Report& report = m_pDirector->report();
    kLogger.info() << "Transition ended:" << report.reason << (report.mixed ? "mixed" : "not mixed")
                   << "late" << report.lateMs << "ms";
    if (!report.mixed && m_pProcessor) {
        // Not played: Auto DJ makes its own
        m_pProcessor->handBackTransition();
    }
    if (report.mixed && m_pDirector->plan() && m_options.pSetHistory) {
        m_options.pSetHistory->record(*m_pDirector->plan(), report.durationMs);
    }
    scheduleRefresh();
}

void AutoDJSmartMixAdapter::handPlan(const TransitionPlan& plan) {
    if (m_pDirector->setPlan(plan)) {
        m_serverPlan = plan;
        refineArmed();
    }
}

void AutoDJSmartMixAdapter::refineArmed() {
    if (!m_options.pStemEvidence || !m_serverPlan ||
            m_pDirector->state() != SmartMixDirector::State::Armed || !m_pDirector->plan() ||
            m_pDirector->plan()->source != TransitionPlan::Source::Server) {
        return;
    }
    const auto result = refineFor(m_fromGroup, m_toGroup, *m_serverPlan);
    if (!result || !result->refined) {
        return;
    }
    if (m_pDirector->refine(result->plan)) {
        kLogger.info() << "Local refinement:" << result->changes.join(QStringLiteral(", "))
                       << "- score" << result->serverScore << "->" << result->score;
    }
}

std::optional<LocalRefiner::Result> AutoDJSmartMixAdapter::refineFor(
        const QString& fromGroup, const QString& toGroup, const TransitionPlan& server) const {
    if (!m_options.pStemEvidence) {
        return std::nullopt;
    }
    const TrackPointer pOutgoing = trackOn(fromGroup);
    const TrackPointer pIncoming = trackOn(toGroup);
    if (!pOutgoing || !pIncoming) {
        return std::nullopt;
    }
    const bool stems = m_options.deckPlaysStems && m_options.deckPlaysStems(fromGroup) &&
            m_options.deckPlaysStems(toGroup);
    // No option the director could no longer start on time
    const auto earliestStartMs = static_cast<qint64>(std::llround(deckPositionMs(fromGroup) +
            SmartMixDirector::kMinRefinementLeadMs * deckRate(fromGroup)));
    return m_options.pStemEvidence->refine(server,
            pOutgoing,
            deckDurationMs(fromGroup),
            pIncoming,
            deckDurationMs(toGroup),
            stems,
            earliestStartMs);
}

void AutoDJSmartMixAdapter::onDirectorStateChanged(SmartMixDirector::State state) {
    if (state != SmartMixDirector::State::Running || !m_pDirector->plan() ||
            !m_options.transitionStarted) {
        return;
    }
    if (const TrackPointer pIncoming = trackOn(m_toGroup)) {
        m_options.transitionStarted(pIncoming, transitionSource(m_pDirector->plan()->source));
    }
}

void AutoDJSmartMixAdapter::noteLimits(const QString& serverId, const TransitionPlan& plan) {
    if (plan.policyLimits) {
        m_limits.insert(serverId, *plan.policyLimits);
    }
}

void AutoDJSmartMixAdapter::scheduleRefresh() {
    m_upcomingAge.invalidate();
    if (!m_settleTimer.isActive()) {
        m_settleTimer.start();
    }
}

void AutoDJSmartMixAdapter::trackPlansChanged(
        const QString& serverId, const QString& entityUid) {
    m_upcomingAge.invalidate();
    kLogger.info() << "The plans of" << entityUid << "on" << serverId
                   << "changed: asking for the next ones again";
    // The edges ahead that had its plans are no longer cached
    scheduleRefresh();
}

void AutoDJSmartMixAdapter::refresh() {
    if (!autoDjInSmartMix() || !m_options.pDbConnectionPool) {
        emit refreshed();
        return;
    }
    auto* pWatcher = new QFutureWatcher<QStringList>(this);
    connect(pWatcher, &QFutureWatcherBase::finished, this, [this, pWatcher] {
        pWatcher->deleteLater();
        requestAhead(pWatcher->result());
    });
    pWatcher->setFuture(
            QtConcurrent::run(&m_pool, [pPool = m_options.pDbConnectionPool]() {
                const mixxx::DbConnectionPooler pooler(pPool);
                return library::readAutoDjQueue(mixxx::DbConnectionPooled(pPool), kQueuePlaces);
            }));
}

void AutoDJSmartMixAdapter::requestAhead(const QStringList& queue) {
    // The track on air, then the queue; the deck that waits holds the first
    // queued track
    QStringList tracks;
    QString onAir;
    int playing = 0;
    const QStringList decks = autoDjDecks();
    for (const QString& group : decks) {
        const TrackPointer pTrack = trackOn(group);
        if (pTrack && m_options.pStemEvidence) {
            // Ready before the director arms, a couple of seconds before
            // Preparing
            m_options.pStemEvidence->prefetch(pTrack);
        }
        if (pTrack && deckControl(group, QStringLiteral("play")).value_or(0.0) > 0.0) {
            ++playing;
            onAir = pTrack->getLocation();
        }
    }
    if (playing == 1) {
        tracks.append(onAir);
    }
    for (const QString& location : queue) {
        if (tracks.isEmpty() || tracks.last() != location) {
            tracks.append(location);
        }
    }
    QHash<QString, QList<PlanEdge>> edges;
    for (int i = 0; i + 1 < tracks.size() && i < 2; ++i) {
        const auto outgoing = m_options.trackOfFile ? m_options.trackOfFile(tracks[i])
                                                    : std::nullopt;
        const auto incoming = m_options.trackOfFile ? m_options.trackOfFile(tracks[i + 1])
                                                    : std::nullopt;
        if (outgoing && incoming && outgoing->serverId == incoming->serverId) {
            edges[outgoing->serverId].append(
                    PlanEdge{outgoing->entityUid, incoming->entityUid, QString(), QString()});
        }
    }
    for (auto it = edges.cbegin(); it != edges.cend(); ++it) {
        PlanClient* pPlans =
                m_options.planClientFor ? m_options.planClientFor(it.key()) : nullptr;
        if (!pPlans) {
            continue;
        }
        const QString serverId = it.key();
        PlanFetch* pFetch = pPlans->requestPlans(it.value(), contextFor(serverId));
        connect(pFetch, &PlanFetch::finished, this, [this, serverId](const PlanResults& results) {
            // The decks look the new plans up at once
            m_upcomingAge.invalidate();
            for (const Result<TransitionPlan>& plan : results.plans) {
                if (plan.ok()) {
                    noteLimits(serverId, plan.value());
                }
            }
            // A handover placed without its plan is placed again with it
            if (std::exchange(m_leadPending, false) && m_pProcessor) {
                m_pProcessor->transitionLeadChanged();
            }
        });
    }
    emit refreshed();
}

} // namespace crate
