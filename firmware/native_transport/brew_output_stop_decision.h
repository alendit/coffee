#ifndef COFFEE_BREW_OUTPUT_STOP_DECISION_H
#define COFFEE_BREW_OUTPUT_STOP_DECISION_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t target_valid;
    uint8_t output_valid;
    uint8_t prediction_valid;
    uint8_t threshold_crossed;
    int32_t target_cg;
    int32_t output_cg;
    int32_t flow_cg_s;
    int64_t predicted_mcg;
    int64_t correction_mcg;
} coffee_brew_output_stop_decision_t;

#ifdef __cplusplus
extern "C" {
#endif

void coffee_brew_output_stop_calculate(
    bool target_valid, float target_output_g,
    bool has_delta, int32_t output_cg,
    int32_t flow_cg_s, bool consumed_sample_matches,
    int32_t runout_cg, uint32_t delay_ms, int32_t learned_correction_cg,
    coffee_brew_output_stop_decision_t *decision);

#ifdef __cplusplus
}
#endif

#endif
