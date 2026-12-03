#pragma once

#include <optional>

#include "crate/smartmix/livemix.h"

class PlayerInfo;

namespace crate {

class AutoDJSmartMixAdapter;
class SmartMixAssist;

/// The transition the decks are on, for LiveMix: with Auto DJ on, the
/// adapter's upcoming edge (only in Crate Smart Mix); otherwise the
/// assistant's plan from Ready on. None unless both decks still hold the
/// plan's tracks. Either source may be missing.
std::optional<LiveMixInput> readLiveMix(const SmartMixAssist* pAssist,
        const AutoDJSmartMixAdapter* pAutoDj,
        PlayerInfo& playerInfo);

} // namespace crate
