#pragma once

#include <QString>
#include <QStringList>

#include "crate/smartmix/transitionplan.h"

namespace crate {

/// Checks a plan Decks changed locally (STEM-D10, plan ST7) before the
/// director plays it: the server's menu is valid as served, a refinement
/// has to prove it still is. The plan must carry the server's
/// `policyLimits`, fit the decks' tracks with them, keep them all (the
/// server's own `limit_violations`, TransitionPlan::limitViolations()), and
/// its stem actions must suit the plan.
///
/// The codes, in this order:
/// - `no_policy_limits`: the server sent no limits, so nothing local may
///   change its plan;
/// - `does_not_fit`: TransitionPlan::validate() with the limits fails on
///   the decks' tracks (`pDetail` says why);
/// - the server's codes of TransitionPlan::limitViolations(), for a plan
///   that mixes();
/// - `stem_actions_need_a_mix`: stem actions on a gapless plan or the
///   planner's short cut;
/// - `drums_only_entry_needs_beatmatch`: the incoming drums alone, off the
///   outgoing beat, only clash;
/// - `stem_bass_handoff_needs_a_handoff`: the bass stems swap at the plan's
///   bass handoff, which the plan must have (and the server's limits allow).
class PlanValidator {
  public:
    static QStringList violations(const TransitionPlan& plan,
            qint64 outgoingDurationMs,
            qint64 incomingDurationMs,
            QString* pDetail = nullptr);

    static bool accepts(const TransitionPlan& plan,
            qint64 outgoingDurationMs,
            qint64 incomingDurationMs) {
        return violations(plan, outgoingDurationMs, incomingDurationMs).isEmpty();
    }
};

} // namespace crate
