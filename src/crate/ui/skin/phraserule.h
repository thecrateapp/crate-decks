#pragma once

#include <QString>
#include <optional>

#include "crate/grid/barlines.h"
#include "crate/ui/skin/crateskin.h"

class QWidget;

namespace crate {

/// What a deck's phrase rule says: "Bar · 49.3", "Phrase 4 · bar 1 of 16"
/// and the beat within the block; all empty without a position.
struct PhraseTexts {
    QString bar;
    QString phrase;
    std::optional<int> beatInPhrase;
};

PhraseTexts phraseTexts(const std::optional<grid::PhrasePosition>& position);

/// Fills the phrase rule of every deck of a loaded CrateDecks skin from the
/// deck's position, grid and `crate_downbeat_position`, with a PhraseRuler
/// in the slot the skin left for it.
void bindPhraseRules(QWidget* pSkinRoot, const SkinVariables& variables);

} // namespace crate
