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
 * A time-pump end/span pair stores total tared cup grams and seconds.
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

#ifdef __cplusplus
extern "C" {
#endif
bool coffee_profile_objective_value_valid(uint32_t pump, float value);
bool coffee_profile_exit_valid(const coffee_profile_exit_t *rule,
        uint32_t stage_count, bool global);
bool coffee_profile_program_valid(const coffee_profile_program_t *program);
float coffee_profile_yield_target(const coffee_profile_program_t *program);
#ifdef __cplusplus
}
#endif

#endif
