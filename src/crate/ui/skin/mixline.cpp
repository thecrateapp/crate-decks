#include "crate/ui/skin/mixline.h"

#include <QBoxLayout>
#include <QLabel>

#include "crate/smartmix/livemix.h"
#include "crate/smartmix/mixlinetext.h"
#include "crate/ui/widgets/instrumentpainter.h"
#include "crate/ui/widgets/progresslane.h"
#include "mixer/playermanager.h"

namespace crate {

namespace {

const QString kSlot = QStringLiteral("CrateNextSlot");

/// Decks A and C, and B and D
QColor deckColour(const QString& group, const widgets::InstrumentStyle& style) {
    int number = 0;
    PlayerManager::isDeckGroup(group, &number);
    return number % 2 == 0 ? style.deckB : style.deckA;
}

void setText(QLabel* pLabel, const QString& text) {
    if (pLabel && pLabel->text() != text) {
        pLabel->setText(text);
    }
}

} // namespace

void bindMixLines(QWidget* pSkinRoot, const SkinVariables& variables, LiveMix* pMix) {
    const QList<QLabel*> placeholders = pSkinRoot->findChildren<QLabel*>(kSlot);
    if (placeholders.isEmpty()) {
        return;
    }
    const widgets::InstrumentStyle style = widgets::InstrumentStyle::fromVariables(variables);
    for (QLabel* pSlot : placeholders) {
        QWidget* const pRow = pSlot->parentWidget();
        auto* const pLayout = pRow ? qobject_cast<QBoxLayout*>(pRow->layout()) : nullptr;
        if (!pLayout) {
            continue;
        }
        // The slot names its deck: "[Channel1]"
        const QString group = pSlot->text().trimmed();
        auto* const pLane = new widgets::ProgressLane(deckColour(group, style), style, pRow);
        pLayout->insertWidget(pLayout->indexOf(pSlot), pLane, 1);
        // Hidden, never deleted: upstream keeps the skin's widgets
        pSlot->hide();
        pSlot->setObjectName(kSlot + QStringLiteral("Placed"));

        QPointer<QLabel> pIcon = pRow->findChild<QLabel*>(QStringLiteral("CrateNextIcon"));
        QPointer<QLabel> pText = pRow->findChild<QLabel*>(QStringLiteral("MonoNext"));
        QPointer<QLabel> pCountdown =
                pRow->findChild<QLabel*>(QStringLiteral("CrateNextCountdown"));
        if (pIcon) {
            // An empty line keeps its height
            QSizePolicy policy = pIcon->sizePolicy();
            policy.setRetainSizeWhenHidden(true);
            pIcon->setSizePolicy(policy);
        }
        const auto show = [group, pLane, pIcon, pText, pCountdown, pMix] {
            const MixLine line = pMix
                    ? mixLineFor(group, pMix->snapshot(), pMix->progress())
                    : MixLine();
            if (pIcon) {
                pIcon->setVisible(!line.isEmpty());
            }
            setText(pText, line.text);
            setText(pCountdown, line.countdown);
            pLane->setFraction(
                    line.isEmpty() ? std::nullopt : std::make_optional(line.fraction));
        };
        if (pMix) {
            QObject::connect(pMix, &LiveMix::changed, pLane, show);
            QObject::connect(pMix, &LiveMix::progressed, pLane, show);
        }
        show();
    }
}

} // namespace crate
