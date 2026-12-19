// Host-only entry points for the upstream decision comparisons and
// pressure handoff replay. FreeRTOS uses the Rust owner directly.
#include "brew_pump_decision.hpp"

static_assert(sizeof(BrewPumpDecisionScratch) == 8776 &&
              offsetof(BrewPumpDecisionScratch, candidate) == 752 &&
              offsetof(BrewPumpDecisionScratch, flow_learner) == 1336 &&
              offsetof(BrewPumpDecisionScratch, profile_program) == 5368 &&
              offsetof(BrewPumpDecisionScratch, flow_learning_shot_id) == 8737,
              "Pump transaction host view");

extern "C" {
void coffee_pump_prepare(BrewPumpDecisionScratch *, const coffee_pump_strength_state_t *,
                         const coffee_pump_flow_model_t *, uint32_t,
                         const coffee_pump_flow_learning_state_t *);
void coffee_pump_retain(BrewPumpDecisionScratch *, const char *);
bool coffee_pump_commit(const BrewPumpDecisionScratch *, coffee_pump_strength_state_t *);
}

void BrewPumpDecisionScratch::prepare(const coffee_pump_strength_state_t &pump,
        const coffee_pump_flow_model_t &model, uint32_t revision,
        const coffee_pump_flow_learning_state_t &prior) {
    coffee_pump_prepare(this, &pump, &model, revision, &prior);
}

void BrewPumpDecisionScratch::retain_completion(const char *original_shot_id) {
    char original[COFFEE_SHOT_ID_BYTES] = {};
    if (original_shot_id) coffee_pump_strength_copy_id(original, original_shot_id);
    coffee_pump_retain(this, original);
}

bool BrewPumpDecisionScratch::apply_to(coffee_pump_strength_state_t &pump) const {
    return coffee_pump_commit(this, &pump);
}
