#include "brew_output_stop_decision.h"

#include <math.h>
#include <string.h>

namespace {
const int32_t kMaximumFlowCgS = 1000;
const int32_t kMaximumCorrectionCg = 1000;
}

extern "C" void coffee_brew_output_stop_calculate(
        bool target_valid, float target_output_g,
        bool has_delta, int32_t output_cg,
        int32_t flow_cg_s, bool consumed_sample_matches,
        int32_t runout_cg, uint32_t delay_ms, int32_t learned_correction_cg,
        coffee_brew_output_stop_decision_t *decision) {
    if (decision == nullptr) return;
    memset(decision, 0, sizeof(*decision));
    if (!target_valid || !isfinite(target_output_g) || target_output_g <= 0.0f)
        return;
    const double centigrams = (double)(target_output_g * 100.0f) + 0.5;
    if (centigrams >= (double)INT32_MAX + 1.0) return;
    const int32_t target_cg = centigrams < 1.0 ? 1 : (int32_t)centigrams;

    decision->target_valid = 1;
    decision->target_cg = target_cg;
    decision->output_valid = has_delta ? 1U : 0U;
    decision->output_cg = has_delta ? output_cg : 0;
    decision->flow_cg_s = flow_cg_s;
    if (has_delta && flow_cg_s > 0 &&
        flow_cg_s <= kMaximumFlowCgS && consumed_sample_matches) {
        int64_t correction_mcg =
            ((int64_t)runout_cg + learned_correction_cg) * 1000LL +
            (int64_t)flow_cg_s * delay_ms;
        int64_t correction_limit_mcg =
            (int64_t)target_cg * 250LL;
        const int64_t maximum_correction_mcg =
            (int64_t)kMaximumCorrectionCg * 1000LL;
        if (correction_limit_mcg > maximum_correction_mcg)
            correction_limit_mcg = maximum_correction_mcg;
        if (correction_mcg < 0) correction_mcg = 0;
        if (correction_mcg > correction_limit_mcg)
            correction_mcg = correction_limit_mcg;
        decision->prediction_valid = 1;
        decision->correction_mcg = correction_mcg;
        decision->predicted_mcg =
            (int64_t)output_cg * 1000LL + correction_mcg;
    }
    decision->threshold_crossed =
        has_delta && output_cg >= target_cg;
    if (!decision->threshold_crossed && decision->prediction_valid &&
        decision->predicted_mcg >= (int64_t)target_cg * 1000LL)
        decision->threshold_crossed = 1;
}
