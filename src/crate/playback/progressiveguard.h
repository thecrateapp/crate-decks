#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "crate/cache/rangemap.h"
#include "crate/playback/audiospan.h"

class ControlObject;
class ControlProxy;

namespace crate::cache {
class ProgressiveDownload;
} // namespace crate::cache

namespace crate::playback {

/// The rate of a download: the bytes that arrived in the last
/// Options::windowMs (3 s), a moving average that falls to 0 when nothing
/// more arrives. Main thread.
class RateMeter {
  public:
    static constexpr qint64 kWindowMs = 3000;
    /// Less than this of samples measures nothing yet.
    static constexpr qint64 kMinimumSpanMs = 500;

    explicit RateMeter(qint64 windowMs = kWindowMs);

    /// `totalBytes` of the file had arrived at `nowMs`.
    void sample(qint64 nowMs, qint64 totalBytes);
    /// Forgets every sample, as when the download starts again.
    void reset();
    /// Bytes a second over the window that ends at `nowMs`; nullopt while
    /// the samples span less than kMinimumSpanMs.
    std::optional<double> bytesPerSecond(qint64 nowMs) const;

  private:
    const qint64 m_windowMs;
    std::deque<std::pair<qint64, qint64>> m_samples;
};

/// What a ProgressiveGuard watches: the download a deck reads.
struct WatchedDownload {
    /// The parts of the file there are.
    std::function<cache::RangeMap()> ranges;
    /// Whether the whole file is there.
    std::function<bool()> isComplete;
    /// Moves the download's read head (ProgressiveDownload::prioritize()).
    std::function<void(qint64 offset)> prioritize;
    qint64 byteLength = -1;
    /// Where the audio is in the file (findAudioSpan()).
    AudioSpan audio;
    /// Its rate, which the one who downloads samples.
    std::shared_ptr<const RateMeter> pRate;

    /// The download `pDownload`, without keeping it alive.
    static WatchedDownload of(const std::shared_ptr<cache::ProgressiveDownload>& pDownload,
            const AudioSpan& audio,
            std::shared_ptr<const RateMeter> pRate);
};

/// The playback rules of one deck that reads a track while it downloads
/// (design D14, plan F4b.PR3), as a model without widgets:
/// - It measures the seconds downloaded ahead of the play head (the
///   contiguous bytes from the play position, mapped onto the audio of the
///   file) and the download's rate (RateMeter) against the track's bitrate.
/// - The rule: at least Options::secondsAhead() seconds ahead (10 by default)
///   and a rate of at least 1.2 times the bitrate, unless the file is there
///   to its end. Below it the deck is buffering: `[ChannelN],crate_buffering`
///   is 1 and the skin shows BUFFERING; `[ChannelN],crate_buffered_ahead`
///   says the seconds ahead.
/// - Below the rule it holds `play`: it sets `[ChannelN],crate_play_inhibit`,
///   with which the deck's engine buffer refuses to turn play on, whatever
///   presses it, and asks (confirmationNeeded()) whether to play anyway when
///   the engine tells of a press (`[ChannelN],crate_play_held`). Once the DJ
///   says yes (confirmPlay()), it plays and does not ask again until the
///   next load. A deck that plays when it falls below the rule goes on.
/// - A seek or a hot cue into a part that is not there makes the deck
///   buffer and moves the download there, until that part arrives.
///
/// The controls exist while it lives, whether a deck reads a download or
/// not; it creates the ones the skin has not. Main thread.
class ProgressiveGuard : public QObject {
    Q_OBJECT
  public:
    static constexpr double kMinimumRateRatio = 1.2;
    static constexpr int kDefaultSecondsAhead = 10;

    struct Options {
        /// The deck, e.g. "[Channel1]".
        QString group;
        /// The seconds ahead the deck needs
        /// (CratePreferences::progressiveSecondsAhead()); 10 without it.
        std::function<int()> secondsAhead;
        double minimumRateRatio = kMinimumRateRatio;
        /// How often it updates while a deck reads a download; 0 for never
        /// by itself (tests call update()). At most 4 times a second, so its
        /// controls change far below 60 Hz (design §9).
        int intervalMs = 250;
        /// Milliseconds of a steady clock; QDateTime's by default.
        std::function<qint64()> nowMs;
    };

    explicit ProgressiveGuard(Options options, QObject* parent = nullptr);
    ~ProgressiveGuard() override;

    const QString& group() const {
        return m_options.group;
    }

    /// The deck loaded a track that reads `download`: a new load, which
    /// asks again before it plays below the rule.
    void attach(WatchedDownload download);
    /// The deck lets go of the download: it plays as any deck.
    void detach();
    bool isAttached() const {
        return m_attached;
    }

    /// Measures again and updates the controls.
    void update();

    bool isBuffering() const {
        return m_buffering;
    }
    /// The seconds downloaded ahead of the play head, as last measured.
    double secondsAhead() const {
        return m_secondsAhead;
    }
    /// The download's rate over the track's bitrate; nullopt while it is
    /// not measured yet.
    std::optional<double> rateRatio() const {
        return m_rateRatio;
    }
    /// The downloaded parts of the audio, as [start, end) fractions of the
    /// track (0 to 1), for the downloaded-ranges lane.
    QList<std::pair<double, double>> downloadedFractions() const;

    /// The DJ plays anyway: it plays now, and asks no more until the next
    /// load.
    void confirmPlay();

  signals:
    void bufferingChanged(bool buffering);
    /// downloadedFractions() may have changed.
    void rangesChanged();
    void attachedChanged(bool attached);
    /// The DJ pressed play below the rule, and play was held.
    void confirmationNeeded(const QString& group);

  private:
    /// The deck's engine buffer refused a press of play.
    void onPlayHeld();
    void connectDeck();
    int requiredSeconds() const;
    qint64 nowMs() const;
    void setBuffering(bool buffering);
    void holdPlay(bool hold);

    const Options m_options;
    WatchedDownload m_download;
    bool m_attached = false;
    bool m_confirmed = false;
    bool m_buffering = false;
    double m_secondsAhead = 0;
    std::optional<double> m_rateRatio;
    /// Where the play head was in a gap when the download was moved there.
    qint64 m_prioritized = -1;
    cache::RangeMap m_lastRanges;
    QTimer m_timer;
    /// Created if the skin has not; the guard writes them through proxies.
    std::unique_ptr<ControlObject> m_pOwnBuffering;
    std::unique_ptr<ControlObject> m_pOwnBufferedAhead;
    ControlProxy* m_pBuffering = nullptr;
    ControlProxy* m_pBufferedAhead = nullptr;
    /// The deck's, once it exists.
    ControlProxy* m_pPlay = nullptr;
    ControlProxy* m_pPlayInhibit = nullptr;
    ControlProxy* m_pPlayHeld = nullptr;
    ControlProxy* m_pPlayPosition = nullptr;
    ControlProxy* m_pDuration = nullptr;
};

} // namespace crate::playback
