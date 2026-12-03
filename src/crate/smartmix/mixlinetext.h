#pragma once

#include <QString>
#include <optional>

#include "crate/smartmix/livemix.h"

namespace crate {

/// What a deck's Smart Mix line says: the transition, its countdown and how
/// full its lane is. All empty for a deck outside the transition.
struct MixLine {
    QString text;
    QString countdown;
    double fraction = 0.0;

    bool isEmpty() const {
        return text.isEmpty();
    }
};

/// The line of the deck `group`: "Smart Mix · next → B · beatmatch · bass
/// swap" and the time to the start (or left, while running) on the outgoing
/// deck; "Smart Mix · incoming from A · enters at intro cue" (or at a time)
/// and the outgoing bar of the entry, then "mixing", on the incoming one.
MixLine mixLineFor(const QString& group,
        const std::optional<LiveMix::Snapshot>& snapshot,
        const std::optional<LiveMix::Progress>& progress);

} // namespace crate
