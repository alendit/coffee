#ifndef COFFEE_RECIPE_PROFILE_H
#define COFFEE_RECIPE_PROFILE_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_RECIPE_PROFILE_VERSION 2U
#define COFFEE_RECIPE_PROFILE_V1_VERSION 1U
#define COFFEE_RECIPE_PROFILE_V1_SIZE 2756U
#define COFFEE_RECIPE_PROFILE_STAGES 16U
#define COFFEE_RECIPE_PROFILE_EXITS 6U
#define COFFEE_RECIPE_PROFILE_MAX_TEXT 24000U
#define COFFEE_RECIPE_PROFILE_TEXT_CHUNK 4096U
#define COFFEE_RECIPE_PROFILE_TRACE_ENTRIES (COFFEE_RECIPE_PROFILE_STAGES + 2U)

enum {
    COFFEE_RECIPE_VICTORIA,
    COFFEE_RECIPE_STAGES,
    COFFEE_RECIPE_DRAFT,
};

enum {
    COFFEE_PROFILE_PUMP_OFF,
    COFFEE_PROFILE_PUMP_DRIVE,
    COFFEE_PROFILE_PUMP_WATER_FLOW,
    COFFEE_PROFILE_PUMP_PRESSURE,
    COFFEE_PROFILE_PUMP_TIME,
};

enum {
    COFFEE_PROFILE_START_LITERAL,
    COFFEE_PROFILE_START_ACTUAL,
    COFFEE_PROFILE_START_PREVIOUS_COMMAND,
};

enum {
    COFFEE_PROFILE_CURVE_HOLD,
    COFFEE_PROFILE_CURVE_LINEAR,
    COFFEE_PROFILE_CURVE_EASE_OUT,
    COFFEE_PROFILE_CURVE_EASE_IN_OUT,
};

enum {
    COFFEE_PROFILE_STAGE_TIME = 1,
    COFFEE_PROFILE_SHOT_TIME,
    COFFEE_PROFILE_STAGE_WATER,
    COFFEE_PROFILE_SHOT_WATER,
    COFFEE_PROFILE_WATER_FROM_STAGE,
    COFFEE_PROFILE_PRESSURE,
    COFFEE_PROFILE_WATER_FLOW,
    COFFEE_PROFILE_CUP_WEIGHT,
    COFFEE_PROFILE_CUP_FLOW,
};

enum {
    COFFEE_PROFILE_ADVANCE = 1,
    COFFEE_PROFILE_FINISH,
    COFFEE_PROFILE_ABORT,
};

/* Units are seconds, mL, bar, mL/s (estimated inlet), g and g/s (cup).
 * A time-pump end/span pair stores additional tared cup grams and seconds.
 * Predictive finish uses the existing native output stop for global cup weight.
 * A water-from-stage exit refers to a zero-based stage index. */
typedef struct {
    uint32_t axis, comparator, action, from_stage;
    float value;
} coffee_profile_exit_t;

/* Victoria's pressure-acquisition stage ends the shot if its target is
 * still unmet at thirty seconds. Imported stages carry their own exits. */
static const coffee_profile_exit_t coffee_victoria_acquisition_abort = {
    COFFEE_PROFILE_STAGE_TIME, 0U, COFFEE_PROFILE_ABORT, 0U, 30.0f
};

typedef struct {
    uint32_t pump, start_source, curve, axis, limit_enabled, exit_count;
    float start, end, span, limit, temperature_c;
    coffee_profile_exit_t exits[COFFEE_RECIPE_PROFILE_EXITS];
} coffee_profile_stage_t;

typedef struct {
    uint32_t version, stage_count, finish_count;
    coffee_profile_exit_t finish[COFFEE_RECIPE_PROFILE_EXITS];
    coffee_profile_stage_t stages[COFFEE_RECIPE_PROFILE_STAGES];
    uint16_t count_time_from[COFFEE_RECIPE_PROFILE_STAGES];
} coffee_profile_program_t;

#if defined(__cplusplus)
static_assert(offsetof(coffee_profile_program_t, count_time_from) ==
                  COFFEE_RECIPE_PROFILE_V1_SIZE,
              "profile v1 prefix must stay compatible with Python");
static_assert(sizeof(coffee_profile_program_t) == 2788,
              "profile program wire layout must stay compatible with Python");
#endif

typedef struct {
    coffee_profile_program_t program;
    uint32_t kind;
    size_t text_length;
    const char *text;
} coffee_profile_write_t;

enum {
    COFFEE_PROFILE_TRACE_ENTER = 1,
    COFFEE_PROFILE_TRACE_STAGE_EXIT,
    COFFEE_PROFILE_TRACE_GLOBAL_EXIT,
    COFFEE_PROFILE_TRACE_PREDICTIVE_YIELD,
    COFFEE_PROFILE_TRACE_PUMP_ON,
};

typedef struct {
    uint32_t elapsed_ms;
    float target, water_ml;
    uint8_t stage, pump, reason, rule, action;
} coffee_profile_trace_entry_t;

static inline bool coffee_profile_objective_value_valid(uint32_t pump, float value) {
    return isfinite(value) && value >= 0.0f &&
        ((pump == COFFEE_PROFILE_PUMP_OFF && value == 0.0f) ||
         (pump == COFFEE_PROFILE_PUMP_DRIVE && value <= 100.0f) ||
         pump == COFFEE_PROFILE_PUMP_WATER_FLOW ||
         (pump == COFFEE_PROFILE_PUMP_PRESSURE && value <= 12.0f) ||
         pump == COFFEE_PROFILE_PUMP_TIME);
}

static inline bool coffee_profile_exit_valid(const coffee_profile_exit_t *rule,
        uint32_t stage_count, bool global) {
    return rule->axis >= COFFEE_PROFILE_STAGE_TIME &&
        rule->axis <= COFFEE_PROFILE_CUP_FLOW &&
        rule->comparator <= 3U && rule->action >= COFFEE_PROFILE_ADVANCE &&
        rule->action <= COFFEE_PROFILE_ABORT && isfinite(rule->value) &&
        rule->value >= 0.0f &&
        (rule->axis != COFFEE_PROFILE_WATER_FROM_STAGE ||
            rule->from_stage < stage_count) &&
        (!global || (rule->action != COFFEE_PROFILE_ADVANCE &&
            rule->axis != COFFEE_PROFILE_STAGE_TIME &&
            rule->axis != COFFEE_PROFILE_STAGE_WATER &&
            (rule->axis != COFFEE_PROFILE_CUP_WEIGHT ||
             (rule->action == COFFEE_PROFILE_FINISH &&
              rule->comparator == 0U && rule->value > 0.0f))));
}

static inline bool coffee_profile_program_valid(const coffee_profile_program_t *program) {
    if (program->version != COFFEE_RECIPE_PROFILE_VERSION ||
        program->stage_count == 0 || program->stage_count > COFFEE_RECIPE_PROFILE_STAGES ||
        program->finish_count > COFFEE_RECIPE_PROFILE_EXITS) return false;
    unsigned predictive_finishes = 0;
    for (uint32_t i = 0; i < program->finish_count; ++i) {
        if (!coffee_profile_exit_valid(&program->finish[i], program->stage_count, true))
            return false;
        predictive_finishes += program->finish[i].axis == COFFEE_PROFILE_CUP_WEIGHT;
    }
    if (predictive_finishes > 1) return false;
    for (uint32_t i = 0; i < program->stage_count; ++i) {
        const coffee_profile_stage_t *stage = &program->stages[i];
        const uint16_t time_scope = program->count_time_from[i];
        const uint16_t eligible_scope = i == 0 ? 0U : (uint16_t)((1U << i) - 1U);
        const bool time_objective = stage->pump == COFFEE_PROFILE_PUMP_TIME;
        const bool pressure_guarded_flow =
            stage->pump == COFFEE_PROFILE_PUMP_WATER_FLOW || time_objective;
        if (stage->start_source > COFFEE_PROFILE_START_PREVIOUS_COMMAND ||
            stage->curve > COFFEE_PROFILE_CURVE_EASE_IN_OUT ||
            (stage->curve == COFFEE_PROFILE_CURVE_HOLD &&
                (stage->start_source == COFFEE_PROFILE_START_PREVIOUS_COMMAND ||
                 (stage->start_source == COFFEE_PROFILE_START_ACTUAL &&
                    stage->pump == COFFEE_PROFILE_PUMP_OFF))) ||
            !coffee_profile_objective_value_valid(stage->pump, stage->start) ||
            !coffee_profile_objective_value_valid(stage->pump, stage->end) ||
            (time_objective && (stage->curve != COFFEE_PROFILE_CURVE_HOLD ||
                stage->start_source != COFFEE_PROFILE_START_LITERAL ||
                stage->axis != COFFEE_PROFILE_STAGE_TIME || stage->end <= 0.0f ||
                !isfinite(stage->span) || stage->span <= 0.0f)) ||
            stage->limit_enabled > 1U ||
            (stage->limit_enabled && !pressure_guarded_flow &&
             stage->pump != COFFEE_PROFILE_PUMP_PRESSURE) ||
            (stage->limit_enabled && (stage->limit <= 0.0f ||
                !coffee_profile_objective_value_valid(
                stage->pump == COFFEE_PROFILE_PUMP_PRESSURE ?
                    COFFEE_PROFILE_PUMP_WATER_FLOW : COFFEE_PROFILE_PUMP_PRESSURE,
                stage->limit))) ||
            (stage->curve != COFFEE_PROFILE_CURVE_HOLD &&
                (!isfinite(stage->span) || stage->span <= 0.0f ||
                 stage->axis < COFFEE_PROFILE_STAGE_TIME || stage->axis > COFFEE_PROFILE_SHOT_WATER)) ||
            !isfinite(stage->temperature_c) || stage->temperature_c < 0.0f ||
            stage->temperature_c > 150.0f || stage->exit_count > COFFEE_RECIPE_PROFILE_EXITS ||
            (stage->start_source == COFFEE_PROFILE_START_PREVIOUS_COMMAND &&
                (i == 0 || program->stages[i - 1].pump != stage->pump)) ||
            (!time_objective && time_scope != 0U) ||
            (time_scope & (uint16_t)~eligible_scope) != 0U)
            return false;
        for (uint32_t j = 0; j < stage->exit_count; ++j) {
            if (!coffee_profile_exit_valid(&stage->exits[j], i + 1U, false))
                return false;
        }
    }
    for (uint32_t i = program->stage_count; i < COFFEE_RECIPE_PROFILE_STAGES; ++i) {
        if (program->count_time_from[i] != 0U) return false;
    }
    return true;
}

static inline float coffee_profile_yield_target(const coffee_profile_program_t *program) {
    for (uint32_t i = 0; i < program->finish_count; ++i) {
        if (program->finish[i].axis == COFFEE_PROFILE_CUP_WEIGHT)
            return program->finish[i].value;
    }
    return 0.0f;
}

#endif
