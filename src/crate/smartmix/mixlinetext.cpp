#include "crate/smartmix/mixlinetext.h"

#include <QCoreApplication>
#include <QStringList>
#include <cmath>

#include "mixer/playermanager.h"

namespace crate {

namespace {

const QString kSeparator = QStringLiteral(" · ");

class Copy {
    Q_DECLARE_TR_FUNCTIONS(crate::MixLine)
};

/// "A" for [Channel1], as the decks are lettered
QString deckLetter(const QString& group) {
    int number = 0;
    if (!PlayerManager::isDeckGroup(group, &number) || number < 1 || number > 26) {
        return group;
    }
    return QString(QChar(u'A' + number - 1));
}

QString minutesAndSeconds(double seconds) {
    const int whole = static_cast<int>(std::max(0.0, seconds));
    return QStringLiteral("%1:%2").arg(whole / 60).arg(whole % 60, 2, 10, QLatin1Char('0'));
}

QString countdownOf(double msLeft) {
    // A countdown shows 0:00 only once it is over
    return minutesAndSeconds(std::ceil(msLeft / 1000.0));
}

QString kindOf(TransitionPlan::Mode mode) {
    switch (mode) {
    case TransitionPlan::Mode::Beatmatch:
        return Copy::tr("beatmatch");
    case TransitionPlan::Mode::Adaptive:
        return Copy::tr("crossfade");
    case TransitionPlan::Mode::Gapless:
        break;
    }
    return Copy::tr("gapless");
}

} // namespace

MixLine mixLineFor(const QString& group,
        const std::optional<LiveMix::Snapshot>& snapshot,
        const std::optional<LiveMix::Progress>& progress) {
    MixLine line;
    if (!snapshot || !progress) {
        return line;
    }
    QStringList parts{Copy::tr("Smart Mix")};
    if (group == snapshot->outgoingGroup) {
        parts << Copy::tr("next → %1").arg(deckLetter(snapshot->incomingGroup))
              << kindOf(snapshot->mode);
        if (snapshot->bassHandoff) {
            parts << Copy::tr("bass swap");
        }
        line.countdown = countdownOf(progress->msLeft);
    } else if (group == snapshot->incomingGroup) {
        parts << Copy::tr("incoming from %1").arg(deckLetter(snapshot->outgoingGroup))
              << (snapshot->entryOnIntroCue
                                 ? Copy::tr("enters at intro cue")
                                 : Copy::tr("enters at %1")
                                           .arg(minutesAndSeconds(snapshot->entryMs / 1000.0)));
        if (progress->running) {
            line.countdown = Copy::tr("mixing");
        } else if (snapshot->entryBar) {
            line.countdown = Copy::tr("bar %1").arg(*snapshot->entryBar);
        } else {
            line.countdown = countdownOf(progress->msLeft);
        }
    } else {
        return line;
    }
    line.text = parts.join(kSeparator);
    line.fraction = progress->fraction;
    return line;
}

} // namespace crate
