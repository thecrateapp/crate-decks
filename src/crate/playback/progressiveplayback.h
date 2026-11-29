#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <functional>

#include "crate/playback/progressiveguard.h"

namespace crate::playback {

/// The ProgressiveGuard of every deck (plan F4b.PR3): CrateLoadCoordinator
/// attaches a deck that reads a download, the skin's downloaded-ranges lane
/// draws its guard, and the library asks the DJ whether to play below the
/// rule (confirmationNeeded()).
///
/// It creates the guards of decks 1 to 4 at once, with their controls, so
/// that they exist before the skin binds them; others when asked for.
class ProgressivePlayback : public QObject {
    Q_OBJECT
  public:
    static constexpr int kDecks = 4;

    /// `secondsAhead`: CratePreferences::progressiveSecondsAhead().
    explicit ProgressivePlayback(std::function<int()> secondsAhead, QObject* parent = nullptr);

    /// The guard of the deck `group`, created the first time.
    ProgressiveGuard* guard(const QString& group);
    /// The deck `group` reads `download`.
    void attach(const QString& group, WatchedDownload download);
    void detach(const QString& group);

  signals:
    /// The DJ pressed play on `group` below the rule; play is held until
    /// ProgressiveGuard::confirmPlay().
    void confirmationNeeded(const QString& group);

  private:
    const std::function<int()> m_secondsAhead;
    QHash<QString, ProgressiveGuard*> m_guards;
};

} // namespace crate::playback
