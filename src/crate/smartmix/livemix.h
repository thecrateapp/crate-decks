#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <optional>
#include <utility>

#include "audio/frame.h"
#include "crate/smartmix/transitionplan.h"
#include "crate/ui/widgets/transitionplanviewmodel.h"

namespace crate {

/// The Smart Mix transition that is coming or playing, as the assistant or
/// Auto DJ knows it right now.
struct LiveMixInput {
    enum class Phase {
        /// The plan waits: nothing is prepared yet.
        Planned,
        /// The director has it and waits for its start.
        Prepared,
        Running,
    };

    Phase phase = Phase::Planned;
    TransitionPlan plan;
    widgets::PlanDeck outgoing;
    widgets::PlanDeck incoming;
    /// Where the outgoing deck is, in its track's milliseconds.
    double outgoingPositionMs = 0.0;
    /// The outgoing deck's downbeat (`crate_downbeat_position`), which its
    /// bars count from.
    std::optional<mixxx::audio::FramePos> outgoingDownbeat;
    /// Running: where the director started and how long it plays (it
    /// shortens a transition to the outgoing track).
    std::optional<std::pair<double, double>> played;
};

/// The transition in progress between two decks, without widgets (design of
/// the live mix display): its moments on each track and how far it is. The
/// decks' marks, lanes and Smart Mix lines read it.
class LiveMix : public QObject {
    Q_OBJECT
  public:
    struct Snapshot {
        LiveMixInput::Phase phase = LiveMixInput::Phase::Planned;
        QString outgoingGroup;
        QString incomingGroup;
        TransitionPlan::Mode mode = TransitionPlan::Mode::Adaptive;
        bool bassHandoff = false;
        /// Outgoing track time
        double startMs = 0.0;
        double exitMs = 0.0;
        std::optional<double> bassSwapMs;
        /// Incoming track time
        double entryMs = 0.0;
        double incomingExitMs = 0.0;
        std::optional<double> incomingBassSwapMs;
        /// The outgoing deck's bar of the entry, as its phrase rule counts it;
        /// none without a grid and a downbeat
        std::optional<int> entryBar;
        /// The plan cued the incoming track on its Intro
        bool entryOnIntroCue = false;
    };
    struct Progress {
        bool running = false;
        /// Real time to the start, or to the exit while running; never
        /// negative.
        double msLeft = 0.0;
        /// Of the way to the start, or of the transition while running
        double fraction = 0.0;
    };
    using Source = std::function<std::optional<LiveMixInput>()>;

    /// How often it reads its source.
    static constexpr int kTickMs = 100;

    explicit LiveMix(QObject* pParent = nullptr);

    /// Where the transition comes from; an empty one clears.
    void setSource(Source source);

    const std::optional<Snapshot>& snapshot() const {
        return m_snapshot;
    }
    std::optional<Progress> progress() const;

  public slots:
    /// Reads the source: lays the transition out again if it is another one,
    /// and follows the outgoing deck.
    void refresh();
    void tick() {
        refresh();
    }

  signals:
    /// Another transition, or none.
    void changed();
    /// The outgoing deck moved.
    void progressed();

  private:
    void layOut(const LiveMixInput& input);

    Source m_source;
    widgets::TransitionPlanViewModel m_model;
    std::optional<Snapshot> m_snapshot;
    /// What m_snapshot was laid out from
    QStringList m_key;
    double m_positionMs = 0.0;
    double m_rate = 1.0;
    QTimer m_timer;
};

} // namespace crate
