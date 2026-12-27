#pragma once
#include "tool_execution_port.hpp"

namespace pal::native_v1::bootstrap {
// All members have joined. Aborting their deliveries cannot undo an effect.
// Preserve the primary failure and never infer replay safety from a missing receipt.
inline void merge_group_abort(Fault* primary, ToolCallOutcome const* pending) {
    if (auto* other = std::get_if<Fault>(pending)) {
        if (other->extent != Extent::not_applied)
            primary->extent = Extent::uncertain;
        primary->diagnostic += "; concurrent tool failure: " + other->diagnostic;
    } else if (auto* result = std::get_if<ToolCallResult>(pending)) {
        auto possible = [](ir::Effect e) {
            return e == ir::Effect::applied || e == ir::Effect::unknown;
        };
        auto effect = result->result.value.effect;
        if ((!effect && !result->receipt) || (effect && possible(*effect)) ||
            (result->receipt && possible(result->receipt->effect)))
            primary->extent = Extent::uncertain;
    } else {
        primary->extent = Extent::uncertain;
        primary->diagnostic += "; unexpected concurrent transform";
    }
}
}
