#include "crate/playback/progressiveplayback.h"

#include "moc_progressiveplayback.cpp"

namespace crate::playback {

ProgressivePlayback::ProgressivePlayback(std::function<int()> secondsAhead, QObject* parent)
        : QObject(parent),
          m_secondsAhead(std::move(secondsAhead)) {
    for (int deck = 1; deck <= kDecks; ++deck) {
        guard(QStringLiteral("[Channel%1]").arg(deck));
    }
}

ProgressiveGuard* ProgressivePlayback::guard(const QString& group) {
    if (ProgressiveGuard* const pGuard = m_guards.value(group)) {
        return pGuard;
    }
    ProgressiveGuard::Options options;
    options.group = group;
    options.secondsAhead = m_secondsAhead;
    auto* const pGuard = new ProgressiveGuard(std::move(options), this);
    connect(pGuard,
            &ProgressiveGuard::confirmationNeeded,
            this,
            &ProgressivePlayback::confirmationNeeded);
    m_guards.insert(group, pGuard);
    return pGuard;
}

void ProgressivePlayback::attach(const QString& group, WatchedDownload download) {
    guard(group)->attach(std::move(download));
}

void ProgressivePlayback::detach(const QString& group) {
    if (ProgressiveGuard* const pGuard = m_guards.value(group)) {
        pGuard->detach();
    }
}

} // namespace crate::playback
