#include "crate/ui/skin/phraserule.h"

#include <QBoxLayout>
#include <QCoreApplication>
#include <QLabel>
#include <QPointer>

#include "control/controlproxy.h"
#include "crate/ui/widgets/instrumentpainter.h"
#include "crate/ui/widgets/phraseruler.h"
#include "mixer/playerinfo.h"
#include "mixer/playermanager.h"
#include "track/track.h"

namespace crate {

namespace {

const QString kSlot = QStringLiteral("CratePhraseRulerSlot");

class Copy {
    Q_DECLARE_TR_FUNCTIONS(crate::PhraseRule)
};

void setText(QLabel* pLabel, const QString& text) {
    if (pLabel && pLabel->text() != text) {
        pLabel->setText(text);
    }
}

std::optional<grid::PhrasePosition> deckPosition(
        const QString& group, double playPosition, double trackSamples) {
    const auto downbeat = grid::deckDownbeat(group);
    const TrackPointer pTrack = PlayerInfo::instance().getTrackInfo(group);
    const mixxx::BeatsPointer pBeats = pTrack ? pTrack->getBeats() : mixxx::BeatsPointer();
    if (!downbeat || !pBeats || trackSamples <= 0.0) {
        return std::nullopt;
    }
    return grid::phrasePositionAt(*pBeats,
            *downbeat,
            mixxx::audio::FramePos::fromEngineSamplePos(playPosition * trackSamples));
}

} // namespace

PhraseTexts phraseTexts(const std::optional<grid::PhrasePosition>& position) {
    PhraseTexts texts;
    if (!position) {
        return texts;
    }
    texts.bar = Copy::tr("Bar · %1.%2").arg(position->bar).arg(position->beat);
    texts.phrase = Copy::tr("Phrase %1 · bar %2 of %3")
                           .arg(position->phrase)
                           .arg(position->barInPhrase)
                           .arg(grid::kBarsPerPhrase);
    texts.beatInPhrase = position->beatInPhrase;
    return texts;
}

void bindPhraseRules(QWidget* pSkinRoot, const SkinVariables& variables) {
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
        int deck = 0;
        PlayerManager::isDeckGroup(group, &deck);
        // Decks A and C, and B and D
        auto* const pRuler = new widgets::PhraseRuler(
                deck % 2 == 0 ? style.deckB : style.deckA, style, pRow);
        pLayout->insertWidget(pLayout->indexOf(pSlot), pRuler, 1);
        // Hidden, never deleted: upstream keeps the skin's widgets
        pSlot->hide();
        pSlot->setObjectName(kSlot + QStringLiteral("Placed"));

        const auto proxy = [&group, pRuler](const char* item) {
            return new ControlProxy(group,
                    QString::fromLatin1(item),
                    pRuler,
                    ControlFlag::AllowMissingOrInvalid);
        };
        ControlProxy* const pPosition = proxy("playposition");
        ControlProxy* const pSamples = proxy("track_samples");
        ControlProxy* const pDownbeat = proxy("crate_downbeat_position");
        QPointer<QLabel> pBar = pRow->findChild<QLabel*>(QStringLiteral("MonoPhraseBar"));
        QPointer<QLabel> pPhrase = pRow->findChild<QLabel*>(QStringLiteral("CratePhraseText"));
        const auto show = [group, pRuler, pPosition, pSamples, pBar, pPhrase] {
            const PhraseTexts texts =
                    phraseTexts(deckPosition(group, pPosition->get(), pSamples->get()));
            setText(pBar, texts.bar);
            setText(pPhrase, texts.phrase);
            pRuler->setBeat(texts.beatInPhrase);
        };
        for (ControlProxy* pControl : {pPosition, pSamples, pDownbeat}) {
            pControl->connectValueChanged(pRuler, show);
        }
        show();
    }
}

} // namespace crate
