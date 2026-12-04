#pragma once

#include "crate/ui/skin/crateskin.h"

class QWidget;

namespace crate {

class LiveMix;

/// Fills the Smart Mix line of every deck of a loaded CrateDecks skin
/// (mixLineFor()), with a ProgressLane in the slot the skin left for it.
/// Without a LiveMix the lines stay empty.
void bindMixLines(QWidget* pSkinRoot, const SkinVariables& variables, LiveMix* pMix);

} // namespace crate
