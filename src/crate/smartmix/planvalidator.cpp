#include "crate/smartmix/planvalidator.h"

namespace crate {

QStringList PlanValidator::violations(const TransitionPlan& plan,
        qint64 outgoingDurationMs,
        qint64 incomingDurationMs,
        QString* pDetail) {
    if (pDetail) {
        pDetail->clear();
    }
    if (!plan.policyLimits) {
        return {QStringLiteral("no_policy_limits")};
    }
    QStringList codes;
    if (const auto problem =
                    plan.validate(outgoingDurationMs, incomingDurationMs, *plan.policyLimits)) {
        codes.append(QStringLiteral("does_not_fit"));
        if (pDetail) {
            *pDetail = *problem;
        }
    }
    const bool mixes = plan.mixes();
    if (mixes) {
        codes.append(plan.limitViolations(*plan.policyLimits));
    }
    const TransitionPlan::StemActions& actions = plan.stemActions;
    if (actions.any() && !mixes) {
        codes.append(QStringLiteral("stem_actions_need_a_mix"));
    }
    if (actions.drumsOnlyEntry && !plan.isBeatmatch()) {
        codes.append(QStringLiteral("drums_only_entry_needs_beatmatch"));
    }
    if (actions.bassOnStems && !plan.hasBassHandoff()) {
        codes.append(QStringLiteral("stem_bass_handoff_needs_a_handoff"));
    }
    return codes;
}

} // namespace crate
