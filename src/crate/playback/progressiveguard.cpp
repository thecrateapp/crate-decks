#include "crate/playback/progressiveguard.h"

#include <QDateTime>
#include <algorithm>
#include <cmath>

#include "control/controlobject.h"
#include "control/controlproxy.h"
#include "crate/cache/progressivedownload.h"
#include "moc_progressiveguard.cpp"
#include "util/logger.h"

namespace crate::playback {

namespace {

const mixxx::Logger kLogger("crate::playback::ProgressiveGuard");

const QString kBufferingItem = QStringLiteral("crate_buffering");
const QString kBufferedAheadItem = QStringLiteral("crate_buffered_ahead");
/// The deck's engine buffer creates them (EngineBuffer, with CRATE).
const QString kPlayInhibitItem = QStringLiteral("crate_play_inhibit");
const QString kPlayHeldItem = QStringLiteral("crate_play_held");

/// The control `key`, created if nothing has (the skin creates the ones
/// it binds before the guard exists).
std::unique_ptr<ControlObject> createIfMissing(const ConfigKey& key) {
    if (ControlObject::exists(key)) {
        return nullptr;
    }
    return std::make_unique<ControlObject>(key);
}

} // namespace

RateMeter::RateMeter(qint64 windowMs)
        : m_windowMs(windowMs) {
}

void RateMeter::sample(qint64 nowMs, qint64 totalBytes) {
    m_samples.emplace_back(nowMs, totalBytes);
    // One sample at or before the window's start stays, as its baseline
    while (m_samples.size() > 2 && m_samples[1].first <= nowMs - m_windowMs) {
        m_samples.pop_front();
    }
}

void RateMeter::reset() {
    m_samples.clear();
}

std::optional<double> RateMeter::bytesPerSecond(qint64 nowMs) const {
    if (m_samples.empty()) {
        return std::nullopt;
    }
    const qint64 windowStart = nowMs - m_windowMs;
    // The baseline: the last sample at or before the window's start, else
    // the first one
    auto baseline = m_samples.cbegin();
    for (auto it = m_samples.cbegin(); it != m_samples.cend() && it->first <= windowStart; ++it) {
        baseline = it;
    }
    const qint64 spanMs = nowMs - std::max(baseline->first, windowStart);
    if (nowMs - baseline->first < kMinimumSpanMs || spanMs <= 0) {
        return std::nullopt;
    }
    // The bytes at the window's start, between the baseline and the next
    // sample
    double startBytes = static_cast<double>(baseline->second);
    const auto next = std::next(baseline);
    if (baseline->first < windowStart && next != m_samples.cend() &&
            next->first > baseline->first) {
        const double share = static_cast<double>(windowStart - baseline->first) /
                static_cast<double>(next->first - baseline->first);
        startBytes += share * static_cast<double>(next->second - baseline->second);
    }
    const double bytes = static_cast<double>(m_samples.back().second) - startBytes;
    return std::max(0.0, bytes) * 1000.0 / static_cast<double>(spanMs);
}

WatchedDownload WatchedDownload::of(const std::shared_ptr<cache::ProgressiveDownload>& pDownload,
        const AudioSpan& audio,
        std::shared_ptr<const RateMeter> pRate) {
    WatchedDownload download;
    const std::weak_ptr<cache::ProgressiveDownload> pWeak = pDownload;
    download.ranges = [pWeak] {
        const std::shared_ptr<cache::ProgressiveDownload> pLocked = pWeak.lock();
        return pLocked ? pLocked->downloadedRanges() : cache::RangeMap();
    };
    download.isComplete = [pWeak] {
        const std::shared_ptr<cache::ProgressiveDownload> pLocked = pWeak.lock();
        return pLocked && pLocked->state() == cache::ProgressiveDownload::State::Complete;
    };
    download.prioritize = [pWeak](qint64 offset) {
        if (const std::shared_ptr<cache::ProgressiveDownload> pLocked = pWeak.lock()) {
            pLocked->prioritize(offset);
        }
    };
    download.byteLength = pDownload ? pDownload->byteLength() : -1;
    download.audio = audio;
    download.pRate = std::move(pRate);
    return download;
}

ProgressiveGuard::ProgressiveGuard(Options options, QObject* parent)
        : QObject(parent),
          m_options(std::move(options)),
          m_pOwnBuffering(createIfMissing(ConfigKey(m_options.group, kBufferingItem))),
          m_pOwnBufferedAhead(createIfMissing(ConfigKey(m_options.group, kBufferedAheadItem))) {
    m_pBuffering = new ControlProxy(m_options.group, kBufferingItem, this);
    m_pBufferedAhead = new ControlProxy(m_options.group, kBufferedAheadItem, this);
    m_pBuffering->set(0.0);
    m_pBufferedAhead->set(0.0);
    m_timer.setInterval(std::max(1, m_options.intervalMs));
    connect(&m_timer, &QTimer::timeout, this, &ProgressiveGuard::update);
    connectDeck();
}

ProgressiveGuard::~ProgressiveGuard() {
    holdPlay(false);
}

void ProgressiveGuard::connectDeck() {
    if (m_pPlay) {
        return;
    }
    // Created with the deck's play control by its engine buffer
    const ConfigKey inhibitKey(m_options.group, kPlayInhibitItem);
    if (!ControlObject::exists(inhibitKey)) {
        // The deck comes later (a skin with more decks): attach() asks again
        return;
    }
    m_pPlay = new ControlProxy(ConfigKey(m_options.group, QStringLiteral("play")), this);
    m_pPlayInhibit = new ControlProxy(inhibitKey, this);
    m_pPlayInhibit->set(0.0);
    m_pPlayHeld = new ControlProxy(ConfigKey(m_options.group, kPlayHeldItem), this);
    // Queued from the thread that pressed play, a controller's or the engine's
    m_pPlayHeld->connectValueChanged(this, &ProgressiveGuard::onPlayHeld);
    // Created with the deck's play control by its engine buffer and player
    m_pPlayPosition = new ControlProxy(ConfigKey(m_options.group, QStringLiteral("playposition")),
            this,
            ControlFlag::NoAssertIfMissing);
    m_pDuration = new ControlProxy(ConfigKey(m_options.group, QStringLiteral("duration")),
            this,
            ControlFlag::NoAssertIfMissing);
}

qint64 ProgressiveGuard::nowMs() const {
    return m_options.nowMs ? m_options.nowMs() : QDateTime::currentMSecsSinceEpoch();
}

int ProgressiveGuard::requiredSeconds() const {
    return m_options.secondsAhead ? m_options.secondsAhead() : kDefaultSecondsAhead;
}

void ProgressiveGuard::attach(WatchedDownload download) {
    connectDeck();
    m_download = std::move(download);
    m_attached = true;
    m_confirmed = false;
    m_prioritized = -1;
    m_lastRanges = cache::RangeMap();
    update();
    if (m_options.intervalMs > 0) {
        m_timer.start();
    }
    emit attachedChanged(true);
    emit rangesChanged();
}

void ProgressiveGuard::detach() {
    if (!m_attached) {
        return;
    }
    m_timer.stop();
    m_attached = false;
    m_download = WatchedDownload();
    holdPlay(false);
    m_secondsAhead = 0;
    m_rateRatio.reset();
    m_lastRanges = cache::RangeMap();
    m_pBufferedAhead->set(0.0);
    setBuffering(false);
    emit attachedChanged(false);
    emit rangesChanged();
}

void ProgressiveGuard::update() {
    if (!m_attached) {
        return;
    }
    const cache::RangeMap ranges = m_download.ranges ? m_download.ranges() : cache::RangeMap();
    if (ranges != m_lastRanges) {
        m_lastRanges = ranges;
        emit rangesChanged();
    }
    const bool complete = m_download.isComplete && m_download.isComplete();
    const AudioSpan& audio = m_download.audio;
    const double duration = m_pDuration ? m_pDuration->get() : 0.0;
    if (!audio.isValid() || duration <= 0.0) {
        // The deck has not loaded the track yet
        m_secondsAhead = 0;
        m_rateRatio.reset();
        holdPlay(!complete && !m_confirmed);
        m_pBufferedAhead->set(0.0);
        setBuffering(!complete);
        return;
    }
    const double bytesPerSecond = static_cast<double>(audio.length()) / duration;
    const double position = std::clamp(m_pPlayPosition ? m_pPlayPosition->get() : 0.0, 0.0, 1.0);
    const qint64 head = audio.start +
            static_cast<qint64>(std::llround(position * static_cast<double>(audio.length())));
    const double remaining = static_cast<double>(audio.end - head) / bytesPerSecond;

    // The contiguous bytes from the play head
    bool toTheEnd = complete;
    double ahead = remaining;
    if (!complete) {
        const std::optional<cache::ByteRange> gap = ranges.firstGapAfter(head, audio.end);
        if (gap) {
            ahead = static_cast<double>(std::max<qint64>(0, gap->start - head)) / bytesPerSecond;
            if (gap->start <= head && m_prioritized != gap->start) {
                // A seek or a hot cue into a part that is not there: the
                // download goes there
                m_prioritized = gap->start;
                if (m_download.prioritize) {
                    m_download.prioritize(head);
                }
            }
        } else {
            toTheEnd = true;
        }
    }
    m_secondsAhead = std::max(0.0, ahead);

    const std::optional<double> rate =
            m_download.pRate ? m_download.pRate->bytesPerSecond(nowMs()) : std::nullopt;
    m_rateRatio = rate ? std::optional<double>(*rate / bytesPerSecond) : std::nullopt;

    const double needed = std::min<double>(requiredSeconds(), remaining);
    // While the rate is not measured yet, the seconds ahead decide alone
    const bool fastEnough = !m_rateRatio || *m_rateRatio >= m_options.minimumRateRatio;
    const bool playable = toTheEnd || (m_secondsAhead >= needed && fastEnough);
    holdPlay(!playable && !m_confirmed);
    m_pBufferedAhead->set(std::round(m_secondsAhead * 10.0) / 10.0);
    setBuffering(!playable);
}

void ProgressiveGuard::setBuffering(bool buffering) {
    m_pBuffering->set(buffering ? 1.0 : 0.0);
    if (buffering != m_buffering) {
        m_buffering = buffering;
        emit bufferingChanged(buffering);
    }
}

void ProgressiveGuard::holdPlay(bool hold) {
    if (m_pPlayInhibit) {
        m_pPlayInhibit->set(hold ? 1.0 : 0.0);
    }
}

QList<std::pair<double, double>> ProgressiveGuard::downloadedFractions() const {
    QList<std::pair<double, double>> fractions;
    const AudioSpan& audio = m_download.audio;
    if (!m_attached || !audio.isValid()) {
        return fractions;
    }
    const bool complete = m_download.isComplete && m_download.isComplete();
    if (complete) {
        fractions.append({0.0, 1.0});
        return fractions;
    }
    const auto fractionOf = [&audio](qint64 byte) {
        return std::clamp(static_cast<double>(byte - audio.start) /
                        static_cast<double>(audio.length()),
                0.0,
                1.0);
    };
    for (const cache::ByteRange& range : m_lastRanges.ranges()) {
        const double start = fractionOf(range.start);
        const double end = fractionOf(range.end);
        if (end > start) {
            fractions.append({start, end});
        }
    }
    return fractions;
}

void ProgressiveGuard::onPlayHeld() {
    // A press that arrives after the rule was met or the deck let go was
    // refused all the same: the next one plays
    if (!m_attached || !m_pPlayInhibit->toBool()) {
        return;
    }
    kLogger.info() << m_options.group << "holds play: not enough downloaded ahead";
    emit confirmationNeeded(m_options.group);
}

void ProgressiveGuard::confirmPlay() {
    if (!m_attached) {
        return;
    }
    m_confirmed = true;
    holdPlay(false);
    if (m_pPlay) {
        m_pPlay->set(1.0);
    }
}

} // namespace crate::playback
