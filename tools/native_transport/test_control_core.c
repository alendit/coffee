#include <stdio.h>
#include <string.h>

#include "builtin_protocol.h"
#include "brew_runtime.h"
#include "control_probe.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

typedef struct {
    coffee_control_event_t events[256];
    size_t count;
    uint64_t clock_us;
} event_log_t;

static coffee_control_descriptor_t builtin_descriptor(
    coffee_builtin_frame_id_t id) {
    const coffee_builtin_frame_descriptor_t *builtin =
        coffee_builtin_frame_descriptor(id);
    coffee_control_descriptor_t descriptor = {0};
    descriptor.length = builtin->length;
    descriptor.header = builtin->header;
    descriptor.checksum_start = builtin->checksum_start;
    descriptor.checksum_end = builtin->checksum_end;
    descriptor.checksum_offset = builtin->checksum_offset;
    descriptor.checksum_mask = builtin->checksum_mask;
    descriptor.hold_us = builtin->hold_us;
    memcpy(descriptor.editable_mask, builtin->editable_mask,
           builtin->length);
    return descriptor;
}

static coffee_control_descriptor_t lcc_descriptor(void) {
    return builtin_descriptor(COFFEE_BUILTIN_FRAME_LCC_COMMAND);
}

static coffee_control_descriptor_t gicar_descriptor(void) {
    return builtin_descriptor(COFFEE_BUILTIN_FRAME_GICAR_REPLY);
}

static void make_frame(const coffee_control_descriptor_t *descriptor,
                       uint8_t *frame, uint8_t seed) {
    memset(frame, 0, descriptor->length);
    frame[0] = descriptor->header;
    for (unsigned i = 1; i < descriptor->length - 1; i++) {
        frame[i] = (uint8_t)((seed + i) & 0x7f);
    }
    frame[descriptor->checksum_offset] =
        coffee_protocol_checksum(frame, descriptor->checksum_start,
                                 descriptor->checksum_end,
                                 descriptor->checksum_mask);
}

static void fix_checksum(const coffee_control_descriptor_t *descriptor,
                         uint8_t *frame) {
    frame[descriptor->checksum_offset] =
        coffee_protocol_checksum(frame, descriptor->checksum_start,
                                 descriptor->checksum_end,
                                 descriptor->checksum_mask);
}

static void set_builtin_signal(uint8_t *frame,
                               coffee_builtin_signal_id_t id, bool value) {
    const coffee_builtin_signal_descriptor_t *signal =
        coffee_builtin_signal_descriptor(id);
    if (value) frame[signal->offset] |= signal->mask;
    else frame[signal->offset] &= (uint8_t)~signal->mask;
}

static bool builtin_signal_is_set(const uint8_t *frame,
                                  coffee_builtin_signal_id_t id) {
    return coffee_builtin_signal_extract(id, frame) != 0;
}

static void make_idle_lcc(uint8_t frame[5], bool heater_on) {
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    make_frame(&descriptor, frame, 31);
    set_builtin_signal(frame, COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, false);
    set_builtin_signal(frame, COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, false);
    set_builtin_signal(frame, COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST,
                       heater_on);
    fix_checksum(&descriptor, frame);
}

static coffee_control_plan_t one_direction_plan(
    const coffee_control_descriptor_t *descriptor,
    coffee_direction_t direction) {
    coffee_control_plan_t plan = {0};
    plan.enabled[direction] = true;
    plan.descriptors[direction] = *descriptor;
    return plan;
}

static int open_with_plan(coffee_control_core_t *core,
                          const coffee_control_plan_t *plan,
                          uint32_t lease_ms) {
    coffee_control_core_init(core);
    if (coffee_control_open(core, "session-a", "runtime-a", "profile-a",
                            7, 1000, lease_ms) != COFFEE_CONTROL_OK) return 1;
    return coffee_control_publish(core, "session-a", plan, 0, 1000, NULL) !=
        COFFEE_CONTROL_OK;
}

static int feed_one(coffee_control_core_t *core, coffee_direction_t direction,
                    uint8_t byte, event_log_t *log) {
    for (unsigned retry = 0; retry < 128; retry++) {
        coffee_control_event_t event = {0};
        bool consumed = false;
        bool ready = coffee_control_feed_byte(core, direction, byte,
            log->clock_us, &event, &consumed);
        if (ready) {
            if (log->count >= sizeof(log->events) / sizeof(log->events[0])) {
                return 1;
            }
            log->events[log->count++] = event;
        }
        if (consumed) {
            log->clock_us += 100;
            return 0;
        }
        if (!ready) return 1;
    }
    return 1;
}

static int feed_part(coffee_control_core_t *core, coffee_direction_t direction,
                     const uint8_t *frame, size_t start, size_t end,
                     event_log_t *log) {
    for (size_t i = start; i < end; i++) {
        if (feed_one(core, direction, frame[i], log)) return 1;
    }
    return 0;
}

static int feed_lcc_at(coffee_control_core_t *core, const uint8_t frame[5],
                       uint64_t start_us, event_log_t *log) {
    log->clock_us = start_us;
    log->count = 0;
    return feed_part(core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, log);
}

static int expect_lcc_window(coffee_control_core_t *core,
                             const uint8_t frame[5], uint64_t start_us,
                             bool expected_on, event_log_t *log) {
    if (feed_lcc_at(core, frame, start_us, log) != 0 || log->count != 1 ||
        !log->events[0].service_action ||
        ((log->events[0].output[2] & 0x08U) != 0) != expected_on ||
        !coffee_control_validate_frame(&log->events[0].descriptor,
                                       log->events[0].output, 5)) {
        return 1;
    }
    return 0;
}

static int expect_lcc_unprogrammed(coffee_control_core_t *core,
                                   const uint8_t frame[5], uint64_t start_us,
                                   event_log_t *log) {
    if (feed_lcc_at(core, frame, start_us, log) != 0) return 1;
    if (log->count == 1) {
        return log->events[0].service_action ||
            memcmp(log->events[0].output, frame, 5) != 0;
    }
    if (log->count != 5) return 1;
    for (unsigned i = 0; i < 5; i++) {
        if (log->events[i].output_length != 1 ||
            log->events[i].output[0] != frame[i]) return 1;
    }
    return 0;
}

static coffee_control_result_t claim_lcc_byte_for_session(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    uint8_t offset, uint8_t mask, uint64_t now_us, uint32_t lease_ms) {
    bool enabled[COFFEE_TRANSPORT_PORTS] = {true, false};
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {
        lcc_descriptor(), {0}
    };
    uint8_t masks[COFFEE_TRANSPORT_PORTS][COFFEE_CONTROL_MAX_FRAME_BYTES] =
        {{0}};
    masks[COFFEE_DIR_LCC_TO_GICAR][offset] = mask;
    return coffee_control_service_claim(core, session_id, owner_id,
        enabled, descriptors, masks, now_us, lease_ms);
}

static coffee_control_result_t claim_builtin_signal(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    coffee_builtin_signal_id_t signal_id, uint64_t now_us,
    uint32_t lease_ms) {
    const coffee_builtin_signal_descriptor_t *signal =
        coffee_builtin_signal_descriptor(signal_id);
    if (signal == NULL) return COFFEE_CONTROL_ERR_INVALID;
    const coffee_direction_t direction =
        signal->direction == COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR ?
        COFFEE_DIR_LCC_TO_GICAR : COFFEE_DIR_GICAR_TO_LCC;
    bool enabled[COFFEE_TRANSPORT_PORTS] = {false, false};
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {{0}};
    uint8_t masks[COFFEE_TRANSPORT_PORTS]
                 [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    enabled[direction] = true;
    descriptors[direction] = direction == COFFEE_DIR_LCC_TO_GICAR ?
        lcc_descriptor() : gicar_descriptor();
    masks[direction][signal->offset] = signal->mask;
    return coffee_control_service_claim(core, session_id, owner_id,
        enabled, descriptors, masks, now_us, lease_ms);
}

static coffee_control_result_t program_builtin_signal(
    coffee_control_core_t *core, const char *session_id, uint32_t owner_id,
    coffee_builtin_signal_id_t signal_id, bool enabled, uint64_t now_us) {
    const coffee_builtin_signal_descriptor_t *signal =
        coffee_builtin_signal_descriptor(signal_id);
    if (signal == NULL) return COFFEE_CONTROL_ERR_INVALID;
    const coffee_direction_t direction =
        signal->direction == COFFEE_PROTOCOL_DIRECTION_LCC_TO_GICAR ?
        COFFEE_DIR_LCC_TO_GICAR : COFFEE_DIR_GICAR_TO_LCC;
    coffee_control_program_step_t step = {0};
    step.duration_frames = 1;
    step.values[signal->offset] = enabled ? signal->mask : 0U;
    return coffee_control_service_program(core, session_id, owner_id,
        direction, 0, false, false, 1, &step, now_us);
}

static coffee_control_result_t claim_lcc_byte(
    coffee_control_core_t *core, uint32_t owner_id, uint8_t offset,
    uint8_t mask, uint64_t now_us, uint32_t lease_ms) {
    return claim_lcc_byte_for_session(core, "session-a", owner_id, offset,
        mask, now_us, lease_ms);
}

static int test_descriptor_and_frame_validation(void) {
    coffee_control_descriptor_t lcc = lcc_descriptor();
    coffee_control_descriptor_t gicar = gicar_descriptor();
    uint8_t frame[COFFEE_CONTROL_MAX_FRAME_BYTES];
    CHECK(coffee_control_validate_descriptor(&lcc));
    CHECK(coffee_control_validate_descriptor(&gicar));
    make_frame(&lcc, frame, 9);
    CHECK(coffee_control_validate_frame(&lcc, frame, 5));
    frame[1] = 0x80;
    fix_checksum(&lcc, frame);
    CHECK(!coffee_control_validate_frame(&lcc, frame, 5));
    make_frame(&lcc, frame, 9);
    frame[2] ^= 1;
    CHECK(!coffee_control_validate_frame(&lcc, frame, 5));
    CHECK(!coffee_control_validate_frame(&lcc, frame, 4));
    lcc.editable_mask[0] = 1;
    CHECK(!coffee_control_validate_descriptor(&lcc));
    return 0;
}

static int test_all_split_points_and_coalesced_both_formats(void) {
    coffee_control_descriptor_t descriptors[2] = {
        lcc_descriptor(), gicar_descriptor(),
    };
    for (unsigned direction = 0; direction < 2; direction++) {
        coffee_control_descriptor_t *descriptor = &descriptors[direction];
        uint8_t frame[COFFEE_CONTROL_MAX_FRAME_BYTES];
        uint8_t pair[COFFEE_CONTROL_MAX_FRAME_BYTES * 2];
        make_frame(descriptor, frame, (uint8_t)(20 + direction));
        memcpy(pair, frame, descriptor->length);
        memcpy(pair + descriptor->length, frame, descriptor->length);
        for (unsigned split = 0; split <= descriptor->length; split++) {
            coffee_control_core_t core;
            coffee_control_plan_t plan = one_direction_plan(
                descriptor, (coffee_direction_t)direction);
            CHECK(!open_with_plan(&core, &plan, 1000));
            event_log_t log = {.clock_us = 1100};
            CHECK(!feed_part(&core, (coffee_direction_t)direction,
                             pair, 0, split, &log));
            CHECK(!feed_part(&core, (coffee_direction_t)direction,
                             pair, split, descriptor->length * 2, &log));
            CHECK(log.count == 2);
            for (unsigned i = 0; i < 2; i++) {
                CHECK(log.events[i].length == descriptor->length);
                CHECK(log.events[i].output_length == descriptor->length);
                CHECK(memcmp(log.events[i].original, frame,
                             descriptor->length) == 0);
                CHECK(memcmp(log.events[i].output, frame,
                             descriptor->length) == 0);
                CHECK(coffee_control_authorize_event(&core, &log.events[i],
                                                     log.clock_us));
            }
        }
    }
    return 0;
}

static int test_gicar_patch_preserves_original_ingress_observation(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = gicar_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_GICAR_TO_LCC);
    coffee_control_rule_t *rule = &plan.rules[COFFEE_DIR_GICAR_TO_LCC][0];
    plan.rule_count[COFFEE_DIR_GICAR_TO_LCC] = 1;
    rule->id = 31;
    rule->direction = COFFEE_DIR_GICAR_TO_LCC;
    rule->action = COFFEE_CONTROL_ACTION_PATCH;
    rule->edit_mask[8] = 0x04;
    rule->edit_value[8] = 0;
    CHECK(!open_with_plan(&core, &plan, 1000));
    uint8_t frame[18];
    make_frame(&descriptor, frame, 10);
    frame[8] |= 0x04;
    fix_checksum(&descriptor, frame);
    event_log_t log = {.clock_us = 1100};
    CHECK(!feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, frame, 0, 18, &log));
    CHECK(log.count == 1 && log.events[0].rule_id == 31);
    CHECK((log.events[0].output[8] & 0x04) == 0);
    CHECK((log.events[0].output[8] & 0x03) == (frame[8] & 0x03));
    CHECK(coffee_control_validate_frame(&descriptor, log.events[0].output, 18));
    coffee_control_poll_t poll = {0};
    CHECK(coffee_control_poll(&core, COFFEE_CONTROL_POLL_MAX, &poll) ==
          COFFEE_CONTROL_OK);
    CHECK(poll.count == 1 && poll.records[0].direction ==
          COFFEE_DIR_GICAR_TO_LCC);
    CHECK(memcmp(poll.records[0].original, frame, 18) == 0);
    return 0;
}

static int test_unknown_passthrough_and_malformed_suffix_rescan(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    CHECK(!open_with_plan(&core, &plan, 1000));
    event_log_t log = {.clock_us = 1100};
    const uint8_t unknown[] = {0x22, 0x33};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, unknown, 0, 2, &log));
    CHECK(log.count == 2 && log.events[0].output[0] == 0x22 &&
          log.events[1].output[0] == 0x33);

    uint8_t frame[5];
    make_frame(&descriptor, frame, 4);
    const uint8_t stream[] = {0x80, 0x80, 5, 6, 7, 18};
    CHECK(frame[4] == 18);
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, stream, 0,
                     sizeof(stream), &log));
    CHECK(log.count == 4);
    CHECK(log.events[2].length == 1 && log.events[2].output[0] == 0x80);
    CHECK(log.events[3].length == 5);
    CHECK(memcmp(log.events[3].output, frame, 5) == 0);
    CHECK(coffee_control_inspect(&core).malformed == 1);
    return 0;
}

static void add_heater_patch(coffee_control_plan_t *plan, uint32_t id,
                             uint8_t value, uint8_t max_applications) {
    coffee_control_rule_t *rule = &plan->rules[COFFEE_DIR_LCC_TO_GICAR][0];
    plan->rule_count[COFFEE_DIR_LCC_TO_GICAR] = 1;
    rule->id = id;
    rule->direction = COFFEE_DIR_LCC_TO_GICAR;
    rule->action = COFFEE_CONTROL_ACTION_PATCH;
    rule->max_applications = max_applications;
    rule->edit_mask[2] = 0x08;
    rule->edit_value[2] = value;
}

static int test_masked_patch_replace_drop_and_checksum(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    add_heater_patch(&plan, 9, 0, 0);
    CHECK(!open_with_plan(&core, &plan, 1000));
    uint8_t frame[5];
    make_frame(&descriptor, frame, 7);
    frame[2] |= 0x08;
    uint32_t sum = frame[0] + frame[1] + frame[2] + frame[3];
    frame[4] = (uint8_t)(sum & 0x7f);
    event_log_t log = {.clock_us = 1100};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1);
    CHECK(log.events[0].rule_id == 9);
    CHECK((log.events[0].output[2] & 0x08) == 0);
    CHECK((log.events[0].output[2] & 0x07) == (frame[2] & 0x07));
    CHECK(coffee_control_validate_frame(&descriptor, log.events[0].output, 5));

    coffee_control_core_init(&core);
    plan = one_direction_plan(&descriptor, COFFEE_DIR_LCC_TO_GICAR);
    plan.rule_count[0] = 1;
    plan.rules[0][0].id = 10;
    plan.rules[0][0].direction = COFFEE_DIR_LCC_TO_GICAR;
    plan.rules[0][0].action = COFFEE_CONTROL_ACTION_REPLACE;
    make_frame(&descriptor, plan.rules[0][0].replacement, 50);
    CHECK(!open_with_plan(&core, &plan, 1000));
    make_frame(&descriptor, frame, 7);
    log = (event_log_t){.clock_us = 1100};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && log.events[0].output[1] == 51);

    coffee_control_core_init(&core);
    plan = one_direction_plan(&descriptor, COFFEE_DIR_LCC_TO_GICAR);
    plan.rule_count[0] = 1;
    plan.rules[0][0].id = 11;
    plan.rules[0][0].direction = COFFEE_DIR_LCC_TO_GICAR;
    plan.rules[0][0].action = COFFEE_CONTROL_ACTION_DROP;
    CHECK(!open_with_plan(&core, &plan, 1000));
    log = (event_log_t){.clock_us = 1100};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && log.events[0].dropped &&
          log.events[0].output_length == 0);
    return 0;
}

static int test_generation_pinning_and_atomic_reject(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    add_heater_patch(&plan, 1, 0, 0);
    CHECK(!open_with_plan(&core, &plan, 1000));
    uint8_t frame[5];
    make_frame(&descriptor, frame, 7);
    frame[2] |= 0x08;
    frame[4] = (uint8_t)((frame[0] + frame[1] + frame[2] + frame[3]) & 0x7f);
    event_log_t log = {.clock_us = 1100};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 2, &log));

    coffee_control_plan_t next = plan;
    next.rules[0][0].edit_value[2] = 0x08;
    uint32_t generation = 0;
    CHECK(coffee_control_publish(&core, "session-a", &next, 1, 2000,
                                 &generation) == COFFEE_CONTROL_OK);
    CHECK(generation == 2);
    coffee_control_plan_t invalid = next;
    invalid.rules[0][0].edit_mask[0] = 0x80;
    CHECK(coffee_control_publish(&core, "session-a", &invalid, 2, 2000,
                                 NULL) == COFFEE_CONTROL_ERR_INVALID);
    CHECK(coffee_control_generation(&core) == 2);

    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 2, 5, &log));
    CHECK(log.count == 1 && log.events[0].generation == 1);
    CHECK((log.events[0].output[2] & 0x08) == 0);
    log.count = 0;
    log.clock_us += 100;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && log.events[0].generation == 2);
    CHECK((log.events[0].output[2] & 0x08) != 0);
    return 0;
}

static int test_midframe_one_shot_reservation_updates_active_generation(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    add_heater_patch(&plan, 44, 0, 1);
    CHECK(!open_with_plan(&core, &plan, 1000));
    uint8_t frame[5];
    make_frame(&descriptor, frame, 7);
    frame[2] |= 0x08;
    fix_checksum(&descriptor, frame);
    event_log_t log = {.clock_us = 1100};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 2, &log));

    coffee_control_plan_t next = plan;
    next.rules[0][0].edit_value[2] = 0x08;
    CHECK(coffee_control_publish(&core, "session-a", &next, 1, 2000,
                                 NULL) == COFFEE_CONTROL_OK);
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 2, 5, &log));
    CHECK(log.count == 1 && log.events[0].generation == 1 &&
          log.events[0].rule_id == 44);
    CHECK(coffee_control_inspect(&core).applied_count == 1);

    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && log.events[0].generation == 2 &&
          log.events[0].rule_id == 0);
    CHECK(memcmp(log.events[0].output, frame, sizeof(frame)) == 0);
    return 0;
}

static int test_service_claims_compose_sequence_and_expire_independently(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 10000) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 1, 2, 0x03, 1000, 100) ==
          COFFEE_CONTROL_OK);

    coffee_control_program_step_t lights[3] = {0};
    lights[0].duration_frames = 1;
    lights[0].values[2] = 0x01;
    lights[1].duration_frames = 1;
    lights[1].values[2] = 0x02;
    lights[2].duration_frames = 1;
    lights[2].values[2] = 0x03;
    CHECK(coffee_control_service_program(&core, "session-a", 1,
        COFFEE_DIR_LCC_TO_GICAR, 0, true, false, 3, lights, 1100) ==
        COFFEE_CONTROL_OK);

    coffee_control_descriptor_t descriptor = lcc_descriptor();
    uint8_t frame[5];
    make_frame(&descriptor, frame, 17);
    frame[2] &= (uint8_t)~0x0bU;
    fix_checksum(&descriptor, frame);
    event_log_t log = {.clock_us = 1200};
    uint8_t malformed[5];
    memcpy(malformed, frame, sizeof(malformed));
    malformed[4] ^= 0x01U;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, malformed, 0, 5, &log));
    CHECK(coffee_control_inspect(&core).validated == 0);
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count >= 1 && log.events[log.count - 1].service_action &&
          coffee_control_inspect(&core).pending_count == 1);
    coffee_control_event_t *first = &log.events[log.count - 1];
    CHECK((first->original[2] & 0x03U) == 0);
    CHECK(first->frame_ready_us >= first->rx_us);
    CHECK((first->output[2] & 0x03U) == 0x01U);
    CHECK(coffee_control_validate_frame(&descriptor, first->output, 5));
    log.count = 0;

    /* Publishing a separate owner while lights run leaves their phase intact. */
    CHECK(claim_lcc_byte(&core, 2, 2, 0x08, log.clock_us, 30) ==
          COFFEE_CONTROL_OK);
    coffee_control_program_step_t heater = {0};
    heater.duration_frames = 1;
    heater.values[2] = 0x08;
    CHECK(coffee_control_service_program(&core, "session-a", 2,
        COFFEE_DIR_LCC_TO_GICAR, 0, false, true, 1, &heater,
        log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 3, 2, 0x01, log.clock_us, 100) ==
          COFFEE_CONTROL_ERR_CONFLICT);
    bool group_enabled[COFFEE_TRANSPORT_PORTS] = {true, false};
    coffee_control_descriptor_t group_descriptors[COFFEE_TRANSPORT_PORTS] = {
        lcc_descriptor(), {0}
    };
    uint8_t group_masks[COFFEE_TRANSPORT_PORTS]
                       [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    group_masks[COFFEE_DIR_LCC_TO_GICAR][1] = 0x01;
    group_masks[COFFEE_DIR_LCC_TO_GICAR][2] = 0x01;
    CHECK(coffee_control_service_claim(&core, "session-a", 4,
        group_enabled, group_descriptors, group_masks, log.clock_us, 100) ==
        COFFEE_CONTROL_ERR_CONFLICT);
    CHECK(coffee_control_service_renew(&core, "session-a", 4, log.clock_us,
        100, NULL) == COFFEE_CONTROL_ERR_EXPIRED);

    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x0bU) == 0x0aU);
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x0bU) == 0x0bU);
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x0bU) == 0x09U);

    /* Expiry between frame validation and TX removes only the stale PID bits. */
    uint64_t heater_expires_us =
        coffee_control_inspect(&core).owner_expiry[1];
    log.clock_us = heater_expires_us - 500U;
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x0bU) == 0x0aU);
    CHECK(coffee_control_authorize_event(&core, &log.events[0],
        heater_expires_us + 1U));
    CHECK((log.events[0].output[2] & 0x0bU) == 0x02U);
    CHECK(coffee_control_service_renew(&core, "session-a", 2,
        heater_expires_us + 1U, 100,
        NULL) == COFFEE_CONTROL_ERR_EXPIRED);
    uint64_t renew_at = heater_expires_us + 1000U;
    CHECK(coffee_control_service_renew(&core, "session-a", 1, renew_at, 100,
        NULL) == COFFEE_CONTROL_OK);
    log.clock_us = renew_at;
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x0bU) == 0x03U);

    uint64_t cancel_at = renew_at + 1000U;
    CHECK(coffee_control_service_cancel(&core, "session-a", 1, cancel_at) ==
          COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 5, 2, 0x01, cancel_at, 100) ==
          COFFEE_CONTROL_ERR_CONFLICT);
    coffee_control_program_step_t finite[2] = {0};
    finite[0].duration_frames = 2;
    finite[0].values[2] = 0x03;
    finite[1].duration_frames = 1;
    finite[1].values[2] = 0x01;
    CHECK(coffee_control_service_program(&core, "session-a", 1,
        COFFEE_DIR_LCC_TO_GICAR, 0, false, false, 2, finite, cancel_at) ==
        COFFEE_CONTROL_OK);
    log.clock_us = cancel_at;
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x0bU) == 0x03U);
    log.clock_us += 1000;
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x0bU) == 0x03U);
    log.clock_us += 1000;
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x0bU) == 0x01U);
    log.clock_us += 1000;
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 &&
          (log.events[0].output[2] & 0x0bU) ==
          (log.events[0].original[2] & 0x0bU));
    CHECK(coffee_control_service_release(&core, "session-a", 1, cancel_at + 4000U) ==
          COFFEE_CONTROL_OK);
    return 0;
}

static int test_service_snapshot_is_pinned_at_frame_start(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 10000) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 81, 2, 0x01, 1000, 1000) ==
          COFFEE_CONTROL_OK);
    coffee_control_program_step_t old_step = {0};
    old_step.duration_frames = 3;
    old_step.values[2] = 0x01;
    CHECK(coffee_control_service_program(&core, "session-a", 81,
        COFFEE_DIR_LCC_TO_GICAR, 0, true, false, 1, &old_step, 1100) ==
        COFFEE_CONTROL_OK);

    coffee_control_descriptor_t descriptor = lcc_descriptor();
    uint8_t frame[5];
    make_frame(&descriptor, frame, 19);
    frame[2] &= (uint8_t)~0x01U;
    fix_checksum(&descriptor, frame);
    event_log_t log = {.clock_us = 1200};
    uint32_t pinned_generation = coffee_control_inspect(&core).service_generation;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 2, &log));

    /* A replacement accepted mid-frame starts at the next unstarted frame. */
    coffee_control_program_step_t new_step = {0};
    new_step.duration_frames = 2;
    new_step.values[2] = 0x00;
    CHECK(coffee_control_service_program(&core, "session-a", 81,
        COFFEE_DIR_LCC_TO_GICAR, 0, true, false, 1, &new_step,
        log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 2, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x01U) == 0x01U &&
          log.events[0].generation == pinned_generation);
    CHECK(coffee_control_inspect(&core).validated == 1);
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count >= 1 &&
          (log.events[log.count - 1U].output[2] & 0x01U) == 0x00U);

    /* Malformed candidates do not consume after_frames or advance phase. */
    CHECK(coffee_control_service_cancel(&core, "session-a", 81,
        log.clock_us) == COFFEE_CONTROL_OK);
    new_step.values[2] = 0x01;
    CHECK(coffee_control_service_program(&core, "session-a", 81,
        COFFEE_DIR_LCC_TO_GICAR, 1, false, false, 1, &new_step,
        log.clock_us) == COFFEE_CONTROL_OK);
    uint8_t malformed[5];
    memcpy(malformed, frame, sizeof(malformed));
    malformed[4] ^= 1;
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, malformed, 0, 5, &log));
    CHECK(coffee_control_inspect(&core).validated == 2);
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count >= 1 &&
          (log.events[log.count - 1U].output[2] & 0x01U) == 0x00U);
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x01U) == 0x01U);
    return 0;
}

static int test_window_program_tracks_elapsed_time_and_candidate_snapshots(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 60000) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 82, 2, 0x08, 1000, 60000) ==
          COFFEE_CONTROL_OK);

    const uint64_t origin_us = 1000000U;
    const uint32_t period_us = 1000000U;
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, 200000U, 2, 0x08,
        1100) == COFFEE_CONTROL_OK);
    uint32_t admitted_generation = coffee_control_inspect(&core).service_generation;
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, 0, 0, 2, 0x08, 1100) ==
        COFFEE_CONTROL_ERR_INVALID);
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, period_us + 1U,
        2, 0x08, 1100) == COFFEE_CONTROL_ERR_INVALID);
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, 1U, 5, 0x08,
        1100) == COFFEE_CONTROL_ERR_INVALID);
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, 1U, 2, 0x01,
        1100) == COFFEE_CONTROL_ERR_INVALID);
    CHECK(coffee_control_inspect(&core).service_generation == admitted_generation);

    coffee_control_descriptor_t descriptor = lcc_descriptor();
    uint8_t frame[5];
    make_frame(&descriptor, frame, 23);
    frame[2] &= (uint8_t)~0x08U;
    fix_checksum(&descriptor, frame);
    event_log_t log = {0};

    CHECK(!expect_lcc_window(&core, frame, 1100000U, true, &log));
    CHECK(!expect_lcc_window(&core, frame, 1199999U, true, &log));
    CHECK(!expect_lcc_window(&core, frame, 1200000U, false, &log));

    /* Update mid-window: the new duty applies at a candidate boundary while
     * retaining the original shot/window origin. */
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, 700000U, 2, 0x08,
        1400000U) == COFFEE_CONTROL_OK);
    CHECK(!expect_lcc_window(&core, frame, 1500000U, true, &log));
    CHECK(!expect_lcc_window(&core, frame, 1800000U, false, &log));
    CHECK(!expect_lcc_window(&core, frame, 2000000U, true, &log));

    /* One microsecond remains observable across a period rollover. */
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, 1U, 2, 0x08,
        2100000U) == COFFEE_CONTROL_OK);
    CHECK(!expect_lcc_window(&core, frame, 2999999U, false, &log));
    CHECK(!expect_lcc_window(&core, frame, 3000000U, true, &log));

    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, 0U, 2, 0x08,
        3100000U) == COFFEE_CONTROL_OK);
    CHECK(!expect_lcc_window(&core, frame, 3300000U, false, &log));
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, period_us, 2, 0x08,
        3400000U) == COFFEE_CONTROL_OK);
    CHECK(!expect_lcc_window(&core, frame, 3500000U, true, &log));
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, 0, 0, 2, 0x08, 3500500U) ==
        COFFEE_CONTROL_ERR_INVALID);

    /* An in-flight candidate keeps its old contribution; the replacement
     * begins with the next candidate, as for existing sequence programs. */
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, 200000U, 2, 0x08,
        4000000U) == COFFEE_CONTROL_OK);
    log.clock_us = 4500000U;
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 2, &log));
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, origin_us, period_us, 600000U, 2, 0x08,
        log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 2, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x08U) == 0);
    CHECK(!expect_lcc_window(&core, frame, 4599000U, true, &log));

    CHECK(coffee_control_service_release(&core, "session-a", 82,
        log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(!coffee_control_direction_enabled(&core,
        COFFEE_DIR_LCC_TO_GICAR));
    CHECK(feed_lcc_at(&core, frame, 4700000U, &log) == 0);
    CHECK(log.count == 5);
    for (unsigned i = 0; i < 5; i++)
        CHECK(log.events[i].output[0] == frame[i]);
    return 0;
}

static int test_native_brew_path_and_heater_compose(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 60000) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 96, 2, 0x30, 1000, 60000) ==
          COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 97, 2, 0x08, 1000, 60000) ==
          COFFEE_CONTROL_OK);
    coffee_control_program_step_t path = {0};
    path.duration_frames = 1;
    path.values[2] = 0x30U;
    CHECK(coffee_control_service_program(&core, "session-a", 96,
        COFFEE_DIR_LCC_TO_GICAR, 0, false, true, 1, &path, 1100U) ==
        COFFEE_CONTROL_OK);
    CHECK(coffee_control_service_program_window(&core, "session-a", 97,
        COFFEE_DIR_LCC_TO_GICAR, 1000000U, 1000000U, 200000U, 2, 0x08U,
        1100U) == COFFEE_CONTROL_OK);

    coffee_control_descriptor_t descriptor = lcc_descriptor();
    uint8_t frame[5];
    make_frame(&descriptor, frame, 23);
    frame[2] &= (uint8_t)~0x38U;
    fix_checksum(&descriptor, frame);
    event_log_t log = {0};
    CHECK(feed_lcc_at(&core, frame, 1100000U, &log) == 0);
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x38U) == 0x38U);
    CHECK(feed_lcc_at(&core, frame, 1300000U, &log) == 0);
    CHECK(log.count == 1 && (log.events[0].output[2] & 0x38U) == 0x30U);
    /* A delayed checksum used to pass the idle path through at 5 ms
     * even with a live brew owner. Complete just inside the 10 ms window. */
    log.count = 0;
    log.clock_us = 1400000U;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 4, &log));
    CHECK(log.count == 0);
    log.clock_us = 1409999U;
    CHECK(!feed_one(&core, COFFEE_DIR_LCC_TO_GICAR, frame[4], &log));
    CHECK(log.count == 1);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], log.clock_us));
    CHECK((log.events[0].output[2] & 0x30U) == 0x30U);
    return 0;
}

static int test_window_cancel_and_reclaim_do_not_restore_old_duty(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 60000) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 82, 2, 0x08, 1000, 60000) ==
          COFFEE_CONTROL_OK);
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, 1000U, 1000000U, 1000000U, 2, 0x08,
        1100U) == COFFEE_CONTROL_OK);

    coffee_control_descriptor_t descriptor = lcc_descriptor();
    uint8_t frame[5];
    make_frame(&descriptor, frame, 29);
    frame[2] &= (uint8_t)~0x08U;
    fix_checksum(&descriptor, frame);
    event_log_t log = {0};
    CHECK(!expect_lcc_window(&core, frame, 1200U, true, &log));

    CHECK(coffee_control_service_cancel(&core, "session-a", 82,
        log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(!expect_lcc_unprogrammed(&core, frame, 2000U, &log));

    /* A later explicit program is valid, then release and same-ID reclaim
     * start with empty program storage. */
    CHECK(coffee_control_service_program_window(&core, "session-a", 82,
        COFFEE_DIR_LCC_TO_GICAR, 1000U, 1000000U, 1000000U, 2, 0x08,
        log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(!expect_lcc_window(&core, frame, 3000U, true, &log));
    CHECK(coffee_control_service_release(&core, "session-a", 82,
        log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 82, 2, 0x08, log.clock_us, 60000) ==
          COFFEE_CONTROL_OK);
    CHECK(!expect_lcc_unprogrammed(&core, frame, 4000U, &log));
    CHECK(coffee_control_service_release(&core, "session-a", 82,
        log.clock_us) == COFFEE_CONTROL_OK);
    return 0;
}

static int test_window_owner_and_session_expiry_clear_held_duty(void) {
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    uint8_t frame[5];
    make_frame(&descriptor, frame, 31);
    frame[2] &= (uint8_t)~0x08U;
    fix_checksum(&descriptor, frame);

    coffee_control_core_t owner_core;
    coffee_control_core_init(&owner_core);
    CHECK(coffee_control_open(&owner_core, "session-a", "runtime-a",
        "profile-a", 7, 1000, 60000) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&owner_core, 83, 2, 0x08, 1000, 10) ==
          COFFEE_CONTROL_OK);
    CHECK(coffee_control_service_program_window(&owner_core, "session-a", 83,
        COFFEE_DIR_LCC_TO_GICAR, 1000U, 1000000U, 1000000U, 2, 0x08,
        1100U) == COFFEE_CONTROL_OK);
    event_log_t owner_log = {0};
    CHECK(!expect_lcc_window(&owner_core, frame, 2000U, true, &owner_log));
    uint64_t owner_expiry = coffee_control_inspect(&owner_core).owner_expiry[0];
    CHECK(owner_expiry == 11000U);
    CHECK(!expect_lcc_unprogrammed(&owner_core, frame, owner_expiry,
                                   &owner_log));
    CHECK(!coffee_control_inspect(&owner_core).owner_expiry[0]);
    CHECK(claim_lcc_byte(&owner_core, 83, 2, 0x08, owner_log.clock_us,
        60000) == COFFEE_CONTROL_OK);
    CHECK(!expect_lcc_unprogrammed(&owner_core, frame,
        owner_log.clock_us + 1000U, &owner_log));
    CHECK(coffee_control_service_release(&owner_core, "session-a", 83,
        owner_log.clock_us) == COFFEE_CONTROL_OK);

    coffee_control_core_t session_core;
    coffee_control_core_init(&session_core);
    CHECK(coffee_control_open(&session_core, "session-a", "runtime-a",
        "profile-a", 7, 1000, 10) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&session_core, 84, 2, 0x08, 1000, 60000) ==
          COFFEE_CONTROL_OK);
    CHECK(coffee_control_service_program_window(&session_core, "session-a",
        84, COFFEE_DIR_LCC_TO_GICAR, 1000U, 1000000U, 1000000U, 2, 0x08,
        1100U) == COFFEE_CONTROL_OK);
    event_log_t session_log = {0};
    CHECK(!expect_lcc_window(&session_core, frame, 2000U, true, &session_log));
    CHECK(!expect_lcc_unprogrammed(&session_core, frame, 11000U,
                                   &session_log));
    CHECK(!coffee_control_inspect(&session_core).session_active && coffee_control_inspect(&session_core).expired);
    for (unsigned i = 0; i < COFFEE_CONTROL_MAX_OWNERS; i++)
        CHECK(!coffee_control_inspect(&session_core).owner_expiry[i]);

    CHECK(coffee_control_open(&session_core, "session-b", "runtime-a",
        "profile-a", 7, session_log.clock_us, 60000) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte_for_session(&session_core, "session-b", 84, 2,
        0x08, session_log.clock_us, 60000) == COFFEE_CONTROL_OK);
    CHECK(!expect_lcc_unprogrammed(&session_core, frame,
        session_log.clock_us + 1000U, &session_log));
    CHECK(coffee_control_service_release(&session_core, "session-b", 84,
        session_log.clock_us) == COFFEE_CONTROL_OK);
    return 0;
}

static int test_reauthorization_preserves_live_contributions(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 60000) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 91, 2, 0x03, 1000, 1000) ==
          COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 92, 2, 0x08, 1000, 1000) ==
          COFFEE_CONTROL_OK);
    coffee_control_program_step_t lights = {0};
    lights.duration_frames = 20;
    lights.values[2] = 0x03;
    coffee_control_program_step_t heater = {0};
    heater.duration_frames = 20;
    heater.values[2] = 0x08;
    CHECK(coffee_control_service_program(&core, "session-a", 91,
        COFFEE_DIR_LCC_TO_GICAR, 0, true, false, 1, &lights, 1100) ==
        COFFEE_CONTROL_OK);
    CHECK(coffee_control_service_program(&core, "session-a", 92,
        COFFEE_DIR_LCC_TO_GICAR, 0, true, false, 1, &heater, 1100) ==
        COFFEE_CONTROL_OK);
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    uint8_t frame[5];
    make_frame(&descriptor, frame, 21);
    frame[2] &= (uint8_t)~0x0bU;
    fix_checksum(&descriptor, frame);
    event_log_t log = {.clock_us = 1200};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2000));
    CHECK((log.events[0].output[2] & 0x0bU) == 0x0bU);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2001));
    CHECK((log.events[0].output[2] & 0x0bU) == 0x0bU);

    /* Cancellation between checks drops that owner, retaining the other. */
    CHECK(coffee_control_service_cancel(&core, "session-a", 92, 2100) ==
          COFFEE_CONTROL_OK);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2200));
    CHECK((log.events[0].output[2] & 0x0bU) == 0x03U);

    /* Release between checks has the same independent revocation behavior. */
    CHECK(coffee_control_service_program(&core, "session-a", 92,
        COFFEE_DIR_LCC_TO_GICAR, 0, true, false, 1, &heater, 2300) ==
        COFFEE_CONTROL_OK);
    log.count = 0;
    log.clock_us = 2400;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 3000));
    CHECK((log.events[0].output[2] & 0x0bU) == 0x0bU);
    CHECK(coffee_control_service_release(&core, "session-a", 92, 3100) ==
          COFFEE_CONTROL_OK);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 3200));
    CHECK((log.events[0].output[2] & 0x0bU) == 0x03U);
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(!coffee_control_inspect(&core).pending_valid);

    coffee_control_core_t expiring_core;
    coffee_control_core_init(&expiring_core);
    CHECK(coffee_control_open(&expiring_core, "session-a", "runtime-a",
        "profile-a", 7, 1000, 60000) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&expiring_core, 93, 2, 0x03, 1000, 1000) ==
          COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&expiring_core, 94, 2, 0x08, 1000, 10) ==
          COFFEE_CONTROL_OK);
    CHECK(coffee_control_service_program(&expiring_core, "session-a", 93,
        COFFEE_DIR_LCC_TO_GICAR, 0, true, false, 1, &lights, 1100) ==
        COFFEE_CONTROL_OK);
    CHECK(coffee_control_service_program(&expiring_core, "session-a", 94,
        COFFEE_DIR_LCC_TO_GICAR, 0, true, false, 1, &heater, 1100) ==
        COFFEE_CONTROL_OK);
    log.count = 0;
    log.clock_us = 1200;
    CHECK(!feed_part(&expiring_core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5,
                     &log));
    CHECK(coffee_control_authorize_event(&expiring_core, &log.events[0],
        10999));
    CHECK((log.events[0].output[2] & 0x0bU) == 0x0bU);
    CHECK(coffee_control_authorize_event(&expiring_core, &log.events[0],
        11001));
    CHECK((log.events[0].output[2] & 0x0bU) == 0x03U);
    coffee_control_complete_event(&expiring_core, &log.events[0]);
    CHECK(!coffee_control_inspect(&expiring_core).pending_valid);
    return 0;
}

static int test_after_frames_begins_after_acceptance_and_valid_frames(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 10000) == COFFEE_CONTROL_OK);
    CHECK(claim_lcc_byte(&core, 95, 2, 0x01, 1000, 1000) ==
          COFFEE_CONTROL_OK);
    coffee_control_program_step_t step = {0};
    step.duration_frames = 2;
    step.values[2] = 0x01;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    uint8_t frame[5];
    make_frame(&descriptor, frame, 23);
    frame[2] &= (uint8_t)~0x01U;
    fix_checksum(&descriptor, frame);
    event_log_t log = {.clock_us = 1100};

    /* The partial candidate predates acceptance and cannot consume after=1. */
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 2, &log));
    CHECK(coffee_control_service_program(&core, "session-a", 95,
        COFFEE_DIR_LCC_TO_GICAR, 1, false, false, 1, &step,
        log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 2, 5, &log));
    CHECK(log.count == 1 && !log.events[0].service_action &&
          (log.events[0].output[2] & 0x01U) == 0);

    /* The first post-acceptance valid frame is skipped; the next is owned. */
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && !log.events[0].service_action &&
          (log.events[0].output[2] & 0x01U) == 0);
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && log.events[0].service_action &&
          (log.events[0].output[2] & 0x01U) == 0x01U);
    return 0;
}

static int test_explicit_gicar_brew_mask_claim(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    coffee_control_descriptor_t descriptor = gicar_descriptor();
    uint8_t frame[18];
    make_frame(&descriptor, frame, 7);
    frame[1] = 0x08;
    fix_checksum(&descriptor, frame);

    /* With no owner, the native control path stays disabled and bytes pass. */
    event_log_t log = {.clock_us = 1000};
    CHECK(!coffee_control_direction_enabled(&core,
        COFFEE_DIR_GICAR_TO_LCC));
    CHECK(!feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, frame, 0, 18, &log));
    CHECK(log.count == 18);
    for (unsigned i = 0; i < 18; i++) {
        CHECK(log.events[i].output_length == 1 &&
              log.events[i].output[0] == frame[i]);
    }

    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, log.clock_us, 10000) == COFFEE_CONTROL_OK);
    bool enabled[COFFEE_TRANSPORT_PORTS] = {false, true};
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {
        {0}, gicar_descriptor()
    };
    uint8_t masks[COFFEE_TRANSPORT_PORTS]
                 [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    masks[COFFEE_DIR_GICAR_TO_LCC][1] = 0x08;
    CHECK(coffee_control_service_claim(&core, "session-a", 71, enabled,
        descriptors, masks, log.clock_us, 1000) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_direction_enabled(&core,
        COFFEE_DIR_GICAR_TO_LCC));

    /* A reservation alone does not write; an explicit program masks the bit. */
    log.count = 0;
    log.clock_us += 100;
    CHECK(!feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, frame, 0, 18, &log));
    CHECK(log.count == 1 && (log.events[0].original[1] & 0x08U) != 0 &&
          (log.events[0].output[1] & 0x08U) != 0);
    coffee_control_program_step_t step = {0};
    step.duration_frames = 1;
    CHECK(coffee_control_service_program(&core, "session-a", 71,
        COFFEE_DIR_GICAR_TO_LCC, 0, true, false, 1, &step,
        log.clock_us) == COFFEE_CONTROL_OK);
    log.count = 0;
    log.clock_us += 100;
    CHECK(!feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, frame, 0, 18, &log));
    CHECK(log.count == 1 && (log.events[0].original[1] & 0x08U) != 0 &&
          (log.events[0].output[1] & 0x08U) == 0);
    CHECK(coffee_control_validate_frame(&descriptor, log.events[0].output, 18));
    CHECK(coffee_control_authorize_event(&core, &log.events[0], log.clock_us));
    CHECK((log.events[0].output[1] & 0x08U) == 0);

    CHECK(coffee_control_service_cancel(&core, "session-a", 71,
        log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_direction_enabled(&core,
        COFFEE_DIR_GICAR_TO_LCC));
    log.count = 0;
    log.clock_us += 100;
    CHECK(!feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, frame, 0, 18, &log));
    CHECK(log.count == 1 &&
          memcmp(log.events[0].original, log.events[0].output, 18) == 0);

    CHECK(coffee_control_service_release(&core, "session-a", 71,
        log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(!coffee_control_direction_enabled(&core,
        COFFEE_DIR_GICAR_TO_LCC));
    log.count = 0;
    log.clock_us += 100;
    CHECK(!feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, frame, 0, 18, &log));
    CHECK(log.count == 18);
    for (unsigned i = 0; i < 18; i++) {
        CHECK(log.events[i].output[0] == frame[i]);
    }

    bool expiring_enabled[COFFEE_TRANSPORT_PORTS] = {false, true};
    coffee_control_descriptor_t expiring_descriptors[COFFEE_TRANSPORT_PORTS] = {
        {0}, gicar_descriptor()
    };
    uint8_t expiring_masks[COFFEE_TRANSPORT_PORTS]
                          [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    expiring_masks[COFFEE_DIR_GICAR_TO_LCC][1] = 0x08;
    uint64_t expiry_start = log.clock_us;
    CHECK(coffee_control_service_claim(&core, "session-a", 72,
        expiring_enabled, expiring_descriptors, expiring_masks, expiry_start,
        10) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_service_program(&core, "session-a", 72,
        COFFEE_DIR_GICAR_TO_LCC, 0, true, false, 1, &step,
        expiry_start) == COFFEE_CONTROL_OK);
    log.count = 0;
    log.clock_us += 100;
    CHECK(!feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, frame, 0, 18, &log));
    CHECK(log.count == 1 && (log.events[0].output[1] & 0x08U) == 0);
    log.count = 0;
    log.clock_us = expiry_start + 10001;
    CHECK(!feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, frame, 0, 18, &log));
    CHECK(log.count == 18);
    for (unsigned i = 0; i < 18; i++) {
        CHECK(log.events[i].output_length == 1 &&
              log.events[i].output[0] == frame[i]);
    }
    CHECK(!coffee_control_direction_enabled(&core,
        COFFEE_DIR_GICAR_TO_LCC));

    /* Reboot clears descriptors, programs, and any implicit rewrite policy. */
    coffee_control_core_init(&core);
    CHECK(!coffee_control_direction_enabled(&core,
        COFFEE_DIR_GICAR_TO_LCC));
    return 0;
}

static int expect_gicar_buttons(coffee_control_core_t *core, event_log_t *log,
                                 uint8_t original, uint8_t forwarded) {
    coffee_control_descriptor_t descriptor = gicar_descriptor();
    uint8_t frame[18];
    make_frame(&descriptor, frame, 0);
    frame[1] = original;
    fix_checksum(&descriptor, frame);
    log->count = 0;
    CHECK(!feed_part(core, COFFEE_DIR_GICAR_TO_LCC, frame, 0, sizeof(frame), log));
    CHECK(log->count == 1);
    coffee_control_event_t *event = &log->events[0];
    CHECK(coffee_control_authorize_event(core, event, log->clock_us));
    CHECK(coffee_control_authorize_event(core, event, log->clock_us + 1));
    CHECK(event->original[1] == original && event->output[1] == forwarded);
    CHECK(coffee_control_validate_frame(&descriptor, event->output, event->output_length));
    event->tx_succeeded = true;
    coffee_control_complete_event(core, event);
    return 0;
}

static int test_brew_interception_forwards_cleaning_in_button_order(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 10000) == COFFEE_CONTROL_OK);
    const coffee_direction_t direction = COFFEE_DIR_GICAR_TO_LCC;
    bool enabled[COFFEE_TRANSPORT_PORTS] = {false, true};
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {
        {0}, gicar_descriptor()
    };
    uint8_t masks[COFFEE_TRANSPORT_PORTS][COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    masks[direction][1] = 0x08U;
    CHECK(coffee_control_service_claim(&core, "session-a",
        COFFEE_BREW_BUTTON_OWNER_ID, enabled, descriptors, masks, 1000, 500) ==
        COFFEE_CONTROL_OK);
    coffee_control_program_step_t brew = {.duration_frames = 1};
    CHECK(coffee_control_service_program(&core, "session-a",
        COFFEE_BREW_BUTTON_OWNER_ID, direction, 0, false, true, 1, &brew, 1100) ==
        COFFEE_CONTROL_OK);
    event_log_t log = {.clock_us = 1200};
    CHECK(!expect_gicar_buttons(&core, &log, 0x20U, 0x20U));
    CHECK(!expect_gicar_buttons(&core, &log, 0, 0));
    CHECK(!expect_gicar_buttons(&core, &log, 0x08U, 0));
    CHECK(!expect_gicar_buttons(&core, &log, 0x28U, 0));

    CHECK(coffee_control_service_cleaning_handoff(&core, "session-a",
        &descriptors[direction], log.clock_us) == COFFEE_CONTROL_OK);
    CHECK(!expect_gicar_buttons(&core, &log, 0x28U, 0x08U));
    CHECK(!expect_gicar_buttons(&core, &log, 0x28U, 0x28U));
    CHECK(!expect_gicar_buttons(&core, &log, 0x28U, 0x28U));
    CHECK(!expect_gicar_buttons(&core, &log, 0, 0));
    return 0;
}

static int test_distinct_frame_descriptors_share_one_direction(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 10000) == COFFEE_CONTROL_OK);
    bool enabled[COFFEE_TRANSPORT_PORTS] = {true, false};
    coffee_control_descriptor_t first[COFFEE_TRANSPORT_PORTS] = {
        lcc_descriptor(), {0}
    };
    coffee_control_descriptor_t second[COFFEE_TRANSPORT_PORTS] = {
        lcc_descriptor(), {0}
    };
    second[0].length = 6;
    second[0].header = 0x82;
    second[0].checksum_end = 4;
    second[0].checksum_offset = 5;
    second[0].editable_mask[4] = 0x7f;
    uint8_t first_masks[COFFEE_TRANSPORT_PORTS]
                       [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    uint8_t second_masks[COFFEE_TRANSPORT_PORTS]
                        [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    first_masks[0][2] = 0x01;
    second_masks[0][2] = 0x01;
    CHECK(coffee_control_service_claim(&core, "session-a", 31, enabled,
        first, first_masks, 1100, 1000) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_service_claim(&core, "session-a", 32, enabled,
        second, second_masks, 1100, 1000) == COFFEE_CONTROL_OK);
    coffee_control_program_step_t first_step = {0};
    first_step.duration_frames = 1;
    first_step.values[2] = 0x01;
    coffee_control_program_step_t second_step = {0};
    second_step.duration_frames = 1;
    second_step.values[2] = 0x01;
    CHECK(coffee_control_service_program(&core, "session-a", 31,
        COFFEE_DIR_LCC_TO_GICAR, 0, false, false, 1, &first_step, 1200) ==
        COFFEE_CONTROL_OK);
    CHECK(coffee_control_service_program(&core, "session-a", 32,
        COFFEE_DIR_LCC_TO_GICAR, 0, false, false, 1, &second_step, 1200) ==
        COFFEE_CONTROL_OK);

    uint8_t frame_a[5];
    uint8_t frame_b[6];
    make_frame(&first[0], frame_a, 2);
    frame_a[2] &= (uint8_t)~0x01U;
    fix_checksum(&first[0], frame_a);
    make_frame(&second[0], frame_b, 3);
    frame_b[2] &= (uint8_t)~0x01U;
    fix_checksum(&second[0], frame_b);
    event_log_t log = {.clock_us = 1300};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame_a, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 1U) == 1U);
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame_b, 0, 6, &log));
    CHECK(log.count == 1 && (log.events[0].output[2] & 1U) == 1U);
    CHECK(coffee_control_validate_frame(&second[0], log.events[0].output, 6));
    return 0;
}

static int test_service_claim_masks_are_composed_by_byte_offset(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 10000) == COFFEE_CONTROL_OK);
    bool enabled[COFFEE_TRANSPORT_PORTS] = {true, false};
    coffee_control_descriptor_t descriptors[COFFEE_TRANSPORT_PORTS] = {
        lcc_descriptor(), {0}
    };
    uint8_t masks[COFFEE_TRANSPORT_PORTS]
                  [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    masks[0][1] = 0x02;
    masks[0][2] = 0x04;
    CHECK(coffee_control_service_claim(&core, "session-a", 41, enabled,
        descriptors, masks, 1100, 1000) == COFFEE_CONTROL_OK);
    uint8_t alias_masks[COFFEE_TRANSPORT_PORTS]
                       [COFFEE_CONTROL_MAX_FRAME_BYTES] = {{0}};
    alias_masks[0][1] = 0x02;
    CHECK(coffee_control_service_claim(&core, "session-a", 42, enabled,
        descriptors, alias_masks, 1100, 1000) == COFFEE_CONTROL_ERR_CONFLICT);
    alias_masks[0][1] = 0x04;
    CHECK(coffee_control_service_claim(&core, "session-a", 42, enabled,
        descriptors, alias_masks, 1100, 1000) == COFFEE_CONTROL_OK);

    coffee_control_program_step_t step = {0};
    step.duration_frames = 1;
    step.values[1] = 0x02;
    step.values[2] = 0x04;
    CHECK(coffee_control_service_program(&core, "session-a", 41,
        COFFEE_DIR_LCC_TO_GICAR, 0, false, false, 1, &step, 1200) ==
        COFFEE_CONTROL_OK);
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    uint8_t frame[5];
    make_frame(&descriptor, frame, 11);
    frame[1] &= (uint8_t)~0x02U;
    frame[2] = (uint8_t)((frame[2] & 0x70U) & (uint8_t)~0x04U);
    fix_checksum(&descriptor, frame);
    event_log_t log = {.clock_us = 1300};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && (log.events[0].output[1] & 0x02U) == 0x02U);
    CHECK((log.events[0].output[2] & 0x04U) == 0x04U);
    CHECK((log.events[0].output[2] & 0x70U) == (frame[2] & 0x70U));
    CHECK(coffee_control_validate_frame(&descriptor, log.events[0].output, 5));
    return 0;
}

static int test_hold_lease_and_authorization_expiry(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    plan.rules[0][0].id = 2;
    plan.rules[0][0].direction = COFFEE_DIR_LCC_TO_GICAR;
    plan.rules[0][0].action = COFFEE_CONTROL_ACTION_DROP;
    plan.rule_count[0] = 1;
    CHECK(!open_with_plan(&core, &plan, 20));
    uint8_t frame[5];
    make_frame(&descriptor, frame, 7);
    event_log_t log = {.clock_us = 1100};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 3, &log));
    coffee_control_event_t event = {0};
    CHECK(coffee_control_service_direction(&core, COFFEE_DIR_LCC_TO_GICAR,
        1100U + 10000U, &event));
    CHECK(event.length == 3 && event.output_length == 3 &&
          memcmp(event.original, frame, 3) == 0);
    CHECK(coffee_control_inspect(&core).hold_expired == 1);

    log.clock_us = 11200U;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && log.events[0].dropped);
    CHECK(!coffee_control_authorize_event(&core, &log.events[0], 22000));
    CHECK(!log.events[0].dropped && log.events[0].output_length == 5);
    CHECK(memcmp(log.events[0].output, frame, 5) == 0);
    CHECK(coffee_control_renew(&core, "session-a", 22000, 1000, NULL) ==
          COFFEE_CONTROL_ERR_EXPIRED);
    return 0;
}

static int test_reopen_waits_for_retained_candidate_flush(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 1000) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_publish(&core, "session-a", &plan, 0, 1000,
                                 NULL) == COFFEE_CONTROL_OK);
    uint8_t frame[5];
    make_frame(&descriptor, frame, 9);
    event_log_t log = {.clock_us = 1100};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 2, &log));
    CHECK(coffee_control_close(&core, "session-a") == COFFEE_CONTROL_OK);
    CHECK(coffee_control_open(&core, "session-b", "runtime-a", "profile-a",
        7, 2000, 1000) == COFFEE_CONTROL_ERR_BUSY);
    CHECK(coffee_control_inspect(&core).buffered == 2);
    coffee_control_event_t pending = {0};
    CHECK(coffee_control_service_direction(&core, COFFEE_DIR_LCC_TO_GICAR,
        2100, &pending));
    CHECK(pending.length == 2 && memcmp(pending.output, frame, 2) == 0);
    CHECK(coffee_control_open(&core, "session-b", "runtime-a", "profile-a",
        7, 2200, 1000) == COFFEE_CONTROL_OK);

    coffee_control_core_t expired_core;
    coffee_control_core_init(&expired_core);
    CHECK(coffee_control_open(&expired_core, "session-c", "runtime-a",
        "profile-a", 7, 1000, 10) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_publish(&expired_core, "session-c", &plan, 0, 1000,
                                 NULL) == COFFEE_CONTROL_OK);
    CHECK(!feed_part(&expired_core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 2,
                     &log));
    coffee_control_event_t expired_prefix = {0};
    CHECK(coffee_control_service_direction(&expired_core,
        COFFEE_DIR_LCC_TO_GICAR, 12000, &expired_prefix));
    CHECK(expired_prefix.length == 2 &&
          memcmp(expired_prefix.output, frame, 2) == 0);
    CHECK(!coffee_control_inspect(&expired_core).session_active && coffee_control_inspect(&expired_core).expired);
    CHECK(coffee_control_open(&expired_core, "session-d", "runtime-a",
        "profile-a", 7, 12001, 1000) == COFFEE_CONTROL_OK);

    coffee_control_core_t injection_core;
    coffee_control_core_init(&injection_core);
    CHECK(coffee_control_open(&injection_core, "session-e", "runtime-a",
        "profile-a", 7, 1000, 1000) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_publish(&injection_core, "session-e", &plan, 0,
                                 1000, NULL) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_inject(&injection_core, "session-e",
        COFFEE_DIR_LCC_TO_GICAR, frame, sizeof(frame), 9, 1100, 1000) ==
        COFFEE_CONTROL_OK);
    coffee_control_event_t started = {0};
    CHECK(coffee_control_take_injection(&injection_core,
        COFFEE_DIR_LCC_TO_GICAR, 1, 1200, &started));
    CHECK(coffee_control_inspect(&injection_core).injection_state == 2);
    CHECK(coffee_control_close(&injection_core, "session-e") ==
          COFFEE_CONTROL_OK);
    CHECK(coffee_control_open(&injection_core, "session-f", "runtime-a",
        "profile-a", 7, 1300, 1000) == COFFEE_CONTROL_ERR_BUSY);
    coffee_control_finish_injection(&injection_core,
        COFFEE_DIR_LCC_TO_GICAR, 9, sizeof(frame), true, false);
    CHECK(coffee_control_open(&injection_core, "session-f", "runtime-a",
        "profile-a", 7, 1400, 1000) == COFFEE_CONTROL_OK);
    return 0;
}

static int test_one_shot_consumption_survives_updates(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    add_heater_patch(&plan, 5, 0, 1);
    CHECK(!open_with_plan(&core, &plan, 1000));
    uint8_t frame[5];
    make_frame(&descriptor, frame, 7);
    frame[2] |= 0x08;
    frame[4] = (uint8_t)((frame[0] + frame[1] + frame[2] + frame[3]) & 0x7f);
    event_log_t log = {.clock_us = 1100};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(coffee_control_inspect(&core).applied_count == 1);
    coffee_control_plan_t same = plan;
    CHECK(coffee_control_publish(&core, "session-a", &same, 1, 2000, NULL) ==
          COFFEE_CONTROL_OK);
    CHECK(coffee_control_inspect(&core).applied_count == 1);
    coffee_control_plan_t changed = same;
    changed.rules[0][0].edit_value[2] = 0x08;
    CHECK(coffee_control_publish(&core, "session-a", &changed, 2, 3000, NULL) ==
          COFFEE_CONTROL_OK);
    CHECK(coffee_control_inspect(&core).applied_count == 1);
    coffee_control_plan_t empty = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    CHECK(coffee_control_publish(&core, "session-a", &empty, 3, 4000, NULL) ==
          COFFEE_CONTROL_OK);
    coffee_control_plan_t readded = changed;
    CHECK(coffee_control_publish(&core, "session-a", &readded, 4, 5000, NULL) ==
          COFFEE_CONTROL_OK);
    CHECK(coffee_control_inspect(&core).applied_count == 1);
    log.count = 0;
    log.clock_us += 100;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && log.events[0].rule_id == 0);

    coffee_control_plan_t fresh_id = readded;
    fresh_id.rules[0][0].id = 6;
    CHECK(coffee_control_publish(&core, "session-a", &fresh_id, 5, 6000, NULL) ==
          COFFEE_CONTROL_OK);
    log.count = 0;
    log.clock_us += 100;
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && log.events[0].rule_id == 6);
    CHECK(coffee_control_generation(&core) == 6);
    return 0;
}

static int test_limited_rule_id_history_is_bounded_atomically(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    coffee_control_core_init(&core);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 1000, 1000) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_publish(&core, "session-a", &plan, 0, 1000, NULL) ==
          COFFEE_CONTROL_OK);
    for (uint32_t id = 1; id <= COFFEE_CONTROL_RULE_ID_HISTORY; id++) {
        plan = one_direction_plan(&descriptor, COFFEE_DIR_LCC_TO_GICAR);
        add_heater_patch(&plan, id, 0, 1);
        CHECK(coffee_control_publish(&core, "session-a", &plan, id, 1000 + id,
                                     NULL) == COFFEE_CONTROL_OK);
    }
    CHECK(coffee_control_inspect(&core).consumed_id_count == COFFEE_CONTROL_RULE_ID_HISTORY);
    plan = one_direction_plan(&descriptor, COFFEE_DIR_LCC_TO_GICAR);
    add_heater_patch(&plan, COFFEE_CONTROL_RULE_ID_HISTORY + 1U, 0, 1);
    CHECK(coffee_control_publish(&core, "session-a", &plan,
        COFFEE_CONTROL_RULE_ID_HISTORY + 1U,
        2000 + COFFEE_CONTROL_RULE_ID_HISTORY, NULL) ==
        COFFEE_CONTROL_ERR_CAPACITY);
    CHECK(coffee_control_generation(&core) ==
          COFFEE_CONTROL_RULE_ID_HISTORY + 1U);
    CHECK(coffee_control_inspect(&core).rule_id ==
          COFFEE_CONTROL_RULE_ID_HISTORY);
    CHECK(coffee_control_inspect(&core).consumed_id_count == COFFEE_CONTROL_RULE_ID_HISTORY &&
          coffee_control_inspect(&core).last_rule ==
              COFFEE_CONTROL_RULE_ID_HISTORY);
    return 0;
}

static int test_injection_boundary_deadline_and_partial_receipt(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    CHECK(!open_with_plan(&core, &plan, 1000));
    uint8_t frame[5];
    make_frame(&descriptor, frame, 9);
    CHECK(coffee_control_inject(&core, "session-a", COFFEE_DIR_LCC_TO_GICAR,
        frame, sizeof(frame), 1, 1100, 10) == COFFEE_CONTROL_OK);
    coffee_control_event_t event = {0};
    CHECK(!coffee_control_take_injection(&core, COFFEE_DIR_LCC_TO_GICAR,
                                         0, 5000, &event));
    CHECK(coffee_control_inspect(&core).injection_pending);

    event_log_t log = {.clock_us = 6000};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    CHECK(log.count == 1 && log.events[0].frame_id != 0);
    CHECK(coffee_control_take_injection(&core, COFFEE_DIR_LCC_TO_GICAR,
        log.events[0].frame_id, 7000, &event));
    CHECK(event.injection && event.request_id == 1 &&
          event.frame_id == log.events[0].frame_id);
    CHECK(memcmp(event.output, frame, 5) == 0);
    coffee_control_finish_injection(&core, COFFEE_DIR_LCC_TO_GICAR, 1,
                                     2, false, false);
    CHECK(coffee_control_inspect(&core).injection_state == 4 && coffee_control_inspect(&core).enqueued == 2);

    CHECK(coffee_control_inject(&core, "session-a", COFFEE_DIR_LCC_TO_GICAR,
        frame, sizeof(frame), 2, 8000, 10) == COFFEE_CONTROL_OK);
    CHECK(!coffee_control_service_direction(&core, COFFEE_DIR_LCC_TO_GICAR,
                                            19000, &event));
    CHECK(!coffee_control_inspect(&core).injection_pending && coffee_control_inspect(&core).injection_error == 3);

    CHECK(coffee_control_inject(&core, "session-a", COFFEE_DIR_LCC_TO_GICAR,
        frame, sizeof(frame), 3, 20000, 10) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_close(&core, "session-a") == COFFEE_CONTROL_OK);
    CHECK(!coffee_control_inspect(&core).injection_pending && coffee_control_inspect(&core).injection_error == 2);
    CHECK(!coffee_control_direction_enabled(&core, COFFEE_DIR_LCC_TO_GICAR));
    return 0;
}

static int test_observation_overflow_is_counted_and_poll_is_bounded(void) {
    coffee_control_core_t core;
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(
        &descriptor, COFFEE_DIR_LCC_TO_GICAR);
    CHECK(!open_with_plan(&core, &plan, 1000));
    event_log_t log = {.clock_us = 1100};
    for (unsigned i = 0; i < COFFEE_CONTROL_OBSERVATION_CAPACITY + 1; i++) {
        uint8_t frame[5];
        make_frame(&descriptor, frame, (uint8_t)i);
        CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, frame, 0, 5, &log));
    }
    CHECK(log.count == COFFEE_CONTROL_OBSERVATION_CAPACITY + 1);
    CHECK(coffee_control_inspect(&core).observation_count == COFFEE_CONTROL_OBSERVATION_CAPACITY);
    CHECK(coffee_control_inspect(&core).observation_lost == 1);
    coffee_control_poll_t poll = {0};
    CHECK(coffee_control_poll(&core, COFFEE_CONTROL_POLL_MAX, &poll) ==
          COFFEE_CONTROL_OK);
    CHECK(poll.count == COFFEE_CONTROL_POLL_MAX && poll.lost == 1);
    CHECK(poll.records[0].sequence == 1 &&
          poll.records[poll.count - 1].sequence == COFFEE_CONTROL_POLL_MAX);
    CHECK(coffee_control_poll(&core, COFFEE_CONTROL_POLL_MAX, &poll) ==
          COFFEE_CONTROL_OK);
    CHECK(poll.count == COFFEE_CONTROL_OBSERVATION_CAPACITY -
          COFFEE_CONTROL_POLL_MAX);
    CHECK(poll.records[0].sequence == COFFEE_CONTROL_POLL_MAX + 1);
    return 0;
}

static int test_request_ledger_session_scope_and_digest_comparison(void) {
    coffee_control_request_ledger_t ledger = {0};
    uint8_t digest_a[32];
    uint8_t digest_b[32];
    memset(digest_a, 0x5a, sizeof(digest_a));
    memcpy(digest_b, digest_a, sizeof(digest_b));
    digest_b[31] ^= 1;
    CHECK(coffee_control_request_ledger_reset(&ledger, "session-a"));

    coffee_control_request_receipt_t *receipt = NULL;
    CHECK(coffee_control_request_begin(&ledger, "session-a", 1, 7,
        digest_a, &receipt) == COFFEE_CONTROL_REQUEST_NEW);
    CHECK(receipt != NULL && ledger.watermark == 7);
    receipt->state = 2;
    receipt->generation = 12;

    coffee_control_request_receipt_t *wrong = NULL;
    CHECK(coffee_control_request_begin(&ledger, "session-b", 1, 8,
        digest_a, &wrong) == COFFEE_CONTROL_REQUEST_SESSION);
    CHECK(wrong == NULL && ledger.watermark == 7);
    CHECK(coffee_control_request_find(&ledger, "session-b", 7) == NULL);
    CHECK(coffee_control_request_find(&ledger, "session-a", 7) == receipt);
    CHECK(receipt->state == 2 && receipt->generation == 12);

    CHECK(coffee_control_request_begin(&ledger, "session-a", 1, 7,
        digest_b, &wrong) == COFFEE_CONTROL_REQUEST_CONFLICT);
    CHECK(wrong == NULL && ledger.watermark == 7);
    CHECK(coffee_control_request_begin(&ledger, "session-a", 1, 7,
        digest_a, &wrong) == COFFEE_CONTROL_REQUEST_DUPLICATE);
    CHECK(wrong == receipt && wrong->generation == 12);

    CHECK(coffee_control_request_begin(&ledger, "session-a", 2, 8,
        digest_a, &wrong) == COFFEE_CONTROL_REQUEST_NEW);
    CHECK(ledger.watermark == 8 && wrong != NULL);
    CHECK(coffee_control_request_ledger_reset(&ledger, "session-b"));
    CHECK(ledger.watermark == 0 &&
          coffee_control_request_find(&ledger, "session-a", 7) == NULL);
    CHECK(coffee_control_request_begin(&ledger, "session-a", 1, 9,
        digest_a, &wrong) == COFFEE_CONTROL_REQUEST_SESSION);
    CHECK(ledger.watermark == 0);
    CHECK(coffee_control_request_begin(&ledger, "", 1, 7,
        digest_a, &wrong) == COFFEE_CONTROL_REQUEST_SESSION);
    CHECK(ledger.watermark == 0);
    CHECK(coffee_control_request_begin(&ledger, "session-b", 1, 7,
        digest_a, &wrong) == COFFEE_CONTROL_REQUEST_NEW);
    CHECK(ledger.watermark == 7 && wrong != NULL && wrong->state == 1);
    return 0;
}

static int test_startup_prime_lifecycle_and_safe_off_fence(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    uint32_t generation = 0;
    CHECK(coffee_control_startup_prime_claim(&core, 1000, 1000000,
        &generation) == COFFEE_CONTROL_OK);
    CHECK(generation != 0 && coffee_control_direction_enabled(
        &core, COFFEE_DIR_LCC_TO_GICAR));
    CHECK(coffee_control_startup_prime_start(&core, generation, 1100,
        COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US) == COFFEE_CONTROL_OK);

    uint8_t idle[5];
    make_idle_lcc(idle, true);
    event_log_t log = {.clock_us = 2000};
    CHECK(!feed_lcc_at(&core, idle, 2000, &log));
    CHECK(log.count == 1 && log.events[0].startup_prime &&
          log.events[0].startup_prime_generation == generation &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP) &&
          !builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE) &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST) &&
          coffee_control_validate_frame(&log.events[0].descriptor,
              log.events[0].output, log.events[0].output_length));
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(coffee_control_inspect(&core).forwarded &&
          coffee_control_inspect(&core).last_path == log.events[0].output[2]);

    CHECK(coffee_control_service_direction(&core,
        COFFEE_DIR_LCC_TO_GICAR,
        1100U + COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US, &log.events[0]));
    CHECK(log.events[0].startup_prime_off &&
          log.events[0].output[2] == idle[2] &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST) &&
          coffee_control_authorize_event(&core, &log.events[0],
              1102U + COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US) &&
          coffee_control_validate_frame(&log.events[0].descriptor,
              log.events[0].output, log.events[0].output_length));
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(!coffee_control_inspect(&core).off_pending &&
          !coffee_control_inspect(&core).forwarded);
    CHECK(!coffee_control_service_direction(&core,
        COFFEE_DIR_LCC_TO_GICAR,
        1103U + COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US, &log.events[0]));

    coffee_control_core_init(&core);
    CHECK(coffee_control_startup_prime_claim(&core, 1000, 1000000,
        &generation) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_startup_prime_start(&core, generation, 1100,
        COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US) == COFFEE_CONTROL_OK);
    CHECK(!feed_lcc_at(&core, idle, 2000, &log));
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(coffee_control_startup_prime_release(&core, generation, 3000,
        true));
    CHECK(coffee_control_inspect(&core).off_pending &&
          coffee_control_startup_prime_generated_command_allowed(
              &core, COFFEE_DIR_LCC_TO_GICAR, 3100) &&
          !coffee_control_startup_prime_generated_command_allowed(
              &core, COFFEE_DIR_GICAR_TO_LCC, 3100));
    uint8_t external[5];
    memcpy(external, idle, sizeof(external));
    set_builtin_signal(external, COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, true);
    set_builtin_signal(external, COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, true);
    coffee_control_descriptor_t lcc = lcc_descriptor();
    fix_checksum(&lcc, external);
    CHECK(!feed_lcc_at(&core, external, 4000, &log));
    CHECK(log.count == 1 &&
          !coffee_control_inspect(&core).prime_active &&
          coffee_control_inspect(&core).off_pending &&
          memcmp(log.events[0].output, external, sizeof(external)) == 0 &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP) &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE));
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(!coffee_control_inspect(&core).off_pending);

    coffee_control_core_init(&core);
    CHECK(coffee_control_startup_prime_claim(&core, 1000, 1000000,
        &generation) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_startup_prime_start(&core, generation, 1100,
        COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 2000, 1000) == COFFEE_CONTROL_OK);
    CHECK(!coffee_control_inspect(&core).prime_active &&
          !coffee_control_inspect(&core).off_pending &&
          coffee_control_inspect(&core).session_active);

    coffee_control_core_init(&core);
    coffee_control_descriptor_t manual_lcc = lcc_descriptor();
    coffee_control_plan_t manual_plan = one_direction_plan(
        &manual_lcc, COFFEE_DIR_LCC_TO_GICAR);
    CHECK(!open_with_plan(&core, &manual_plan, 1000));
    CHECK(coffee_control_close(&core, "session-a") == COFFEE_CONTROL_OK);
    CHECK(coffee_control_startup_prime_claim(&core, 2500, 1000000,
        &generation) == COFFEE_CONTROL_OK);

    coffee_control_core_init(&core);
    CHECK(coffee_control_startup_prime_claim(&core, 1000, 1000000,
        &generation) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_startup_prime_start(&core, generation, 1100,
        COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US) == COFFEE_CONTROL_OK);
    make_idle_lcc(idle, true);
    CHECK(!feed_lcc_at(&core, idle, 2000, &log));
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(coffee_control_startup_prime_release(&core, generation, 3000,
        true) && coffee_control_inspect(&core).off_pending);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 4000, 1000) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_inspect(&core).off_pending && coffee_control_inspect(&core).session_active &&
          !coffee_control_startup_prime_generated_command_allowed(
              &core, COFFEE_DIR_LCC_TO_GICAR, 4100));
    CHECK(coffee_control_service_direction(&core,
              COFFEE_DIR_LCC_TO_GICAR, 4100, &log.events[0]) &&
          log.events[0].startup_prime_off &&
          coffee_control_authorize_event(&core, &log.events[0], 4100) &&
          log.events[0].output[2] == idle[2]);
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(!coffee_control_inspect(&core).off_pending &&
          !coffee_control_service_direction(&core,
              COFFEE_DIR_LCC_TO_GICAR, 4101, &log.events[0]));

    coffee_control_core_init(&core);
    CHECK(coffee_control_startup_prime_claim(&core, 1000, 1000000,
        &generation) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_startup_prime_start(&core, generation, 1100,
        COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US) == COFFEE_CONTROL_OK);
    make_idle_lcc(idle, true);
    CHECK(!feed_lcc_at(&core, idle, 2000, &log));
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(coffee_control_startup_prime_release(&core, generation, 3000,
        true) && coffee_control_inspect(&core).off_pending);
    CHECK(coffee_control_open(&core, "session-a", "runtime-a", "profile-a",
        7, 4000, 1000) == COFFEE_CONTROL_OK);
    memcpy(external, idle, sizeof(external));
    set_builtin_signal(external, COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, true);
    set_builtin_signal(external, COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, true);
    fix_checksum(&lcc, external);
    CHECK(!feed_lcc_at(&core, external, 4200, &log));
    CHECK(log.count == 1 &&
          memcmp(log.events[0].output, external, sizeof(external)) == 0 &&
          coffee_control_inspect(&core).off_pending);
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(!coffee_control_inspect(&core).off_pending &&
          !coffee_control_service_direction(&core,
              COFFEE_DIR_LCC_TO_GICAR, 4300, &log.events[0]));

    coffee_control_core_init(&core);
    CHECK(coffee_control_startup_prime_claim(&core, 1000, 1000000,
        &generation) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_startup_prime_start(&core, generation, 1100,
        COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US) == COFFEE_CONTROL_OK);
    make_idle_lcc(idle, false);
    CHECK(!feed_lcc_at(&core, idle, 2000, &log));
    CHECK(log.count == 1 && log.events[0].startup_prime);
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    uint8_t gicar[18];
    coffee_control_descriptor_t gicar_desc = gicar_descriptor();
    make_frame(&gicar_desc, gicar, 23);
    set_builtin_signal(gicar, COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON, true);
    fix_checksum(&gicar_desc, gicar);
    log.clock_us = 3000;
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, gicar, 0,
                     sizeof(gicar), &log));
    CHECK(!coffee_control_inspect(&core).prime_active && coffee_control_inspect(&core).off_pending &&
          log.count == 1);
    return 0;
}

static int test_startup_prime_claim_only_is_preempted_by_live_shot(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    uint32_t generation = 0;
    CHECK(coffee_control_startup_prime_claim(&core, 1000, 1000000,
        &generation) == COFFEE_CONTROL_OK);
    CHECK(generation != 0 && !coffee_control_inspect(&core).prime_programmed &&
          coffee_control_startup_prime_current(&core, generation, 1100));

    uint8_t shot[5];
    make_idle_lcc(shot, true);
    set_builtin_signal(shot, COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, true);
    set_builtin_signal(shot, COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, true);
    coffee_control_descriptor_t descriptor = lcc_descriptor();
    fix_checksum(&descriptor, shot);
    event_log_t log = {.clock_us = 1200};
    CHECK(feed_lcc_at(&core, shot, 1200, &log) == 0);
    CHECK(log.count == 1 &&
          memcmp(log.events[0].output, shot, sizeof(shot)) == 0 &&
          !log.events[0].startup_prime && !log.events[0].dropped &&
          !coffee_control_inspect(&core).prime_active &&
          !coffee_control_inspect(&core).off_pending &&
          !coffee_control_startup_prime_current(&core, generation, 1300));
    return 0;
}

static int test_startup_prime_service_role_and_owner_masks(void) {
    static const char service_id[] = "service-session-a";
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open_with_role(&core, service_id, "runtime-a",
        "profile-a", 7, 1000, 60000, true) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_inspect(&core).session_active && coffee_control_inspect(&core).service_session &&
          !coffee_control_inspect(&core).service_mode);

    coffee_control_descriptor_t lcc = lcc_descriptor();
    coffee_control_plan_t raw_plan = one_direction_plan(
        &lcc, COFFEE_DIR_LCC_TO_GICAR);
    CHECK(coffee_control_publish(&core, service_id, &raw_plan, 0, 1100,
        NULL) == COFFEE_CONTROL_ERR_BUSY);
    uint8_t raw_frame[5];
    make_idle_lcc(raw_frame, false);
    CHECK(coffee_control_inject(&core, service_id,
        COFFEE_DIR_LCC_TO_GICAR, raw_frame, sizeof(raw_frame), 1,
        1100, 1000) == COFFEE_CONTROL_ERR_BUSY);

    uint32_t generation = 0;
    CHECK(coffee_control_startup_prime_claim(&core, 1200, 1000000,
        &generation) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_startup_prime_start(&core, generation, 1300,
        COFFEE_CONTROL_STARTUP_PRIME_MAX_ON_US) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_startup_prime_current(&core, generation, 1400));
    event_log_t log = {.clock_us = 1500};
    CHECK(!coffee_control_service_direction(&core,
        COFFEE_DIR_LCC_TO_GICAR, 1500, &log.events[0]));
    CHECK(coffee_control_startup_prime_current(&core, generation, 1500));

    CHECK(claim_builtin_signal(&core, service_id, 1,
        COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST, 1600, 10000) ==
        COFFEE_CONTROL_OK);
    CHECK(claim_builtin_signal(&core, service_id, 2,
        COFFEE_BUILTIN_SIGNAL_TOP_BREW_LED, 1600, 10000) ==
        COFFEE_CONTROL_OK);
    CHECK(coffee_control_inspect(&core).service_mode &&
          coffee_control_startup_prime_current(&core, generation, 1600));
    CHECK(program_builtin_signal(&core, service_id, 1,
        COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST, true, 1700) ==
        COFFEE_CONTROL_OK);
    CHECK(program_builtin_signal(&core, service_id, 2,
        COFFEE_BUILTIN_SIGNAL_TOP_BREW_LED, true, 1700) ==
        COFFEE_CONTROL_OK);
    CHECK(!coffee_control_service_direction(&core,
        COFFEE_DIR_LCC_TO_GICAR, 1750, &log.events[0]) &&
        coffee_control_startup_prime_current(&core, generation, 1750));

    uint8_t idle[5];
    make_idle_lcc(idle, false);
    set_builtin_signal(idle, COFFEE_BUILTIN_SIGNAL_TOP_BREW_LED, false);
    fix_checksum(&lcc, idle);
    CHECK(!feed_lcc_at(&core, idle, 2000, &log) && log.count == 1 &&
          coffee_control_authorize_event(&core, &log.events[0], 2000) &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP) &&
          !builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE) &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST) &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_TOP_BREW_LED));
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(coffee_control_startup_prime_current(&core, generation, 2100));

    CHECK(claim_builtin_signal(&core, service_id, 3,
        COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, 2200, 10000) ==
        COFFEE_CONTROL_OK);
    CHECK(!coffee_control_inspect(&core).prime_active &&
          coffee_control_inspect(&core).off_pending);
    CHECK(claim_builtin_signal(&core, service_id, 4,
        COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, 2300, 10000) ==
        COFFEE_CONTROL_OK);
    CHECK(program_builtin_signal(&core, service_id, 3,
        COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, true, 2400) ==
        COFFEE_CONTROL_OK);
    CHECK(program_builtin_signal(&core, service_id, 4,
        COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, true, 2400) ==
        COFFEE_CONTROL_OK);
    CHECK(!feed_lcc_at(&core, idle, 2500, &log) && log.count == 1 &&
          coffee_control_authorize_event(&core, &log.events[0], 2500) &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP) &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE));
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(!coffee_control_inspect(&core).off_pending);

    const coffee_builtin_signal_id_t conflicting_signals[] = {
        COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP,
        COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE,
    };
    for (size_t index = 0;
         index < sizeof(conflicting_signals) / sizeof(conflicting_signals[0]);
         index++) {
        coffee_control_core_init(&core);
        CHECK(coffee_control_open_with_role(&core, service_id, "runtime-a",
            "profile-a", 7, 1000, 60000, true) == COFFEE_CONTROL_OK);
        CHECK(claim_builtin_signal(&core, service_id, 7,
            conflicting_signals[index], 1100, 10000) ==
            COFFEE_CONTROL_OK);
        CHECK(coffee_control_startup_prime_claim(&core, 1200, 1000000,
            &generation) == COFFEE_CONTROL_ERR_BUSY);
    }
    return 0;
}

static int test_preinfusion_native_path_and_scoped_stop(void) {
    coffee_control_core_t core = {0};
    coffee_control_core_init(&core);
    event_log_t log = {0};
    uint8_t active_lcc[5];
    make_idle_lcc(active_lcc, true);
    set_builtin_signal(active_lcc, COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, true);
    set_builtin_signal(active_lcc, COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, true);
    coffee_control_descriptor_t lcc = lcc_descriptor();
    fix_checksum(&lcc, active_lcc);
    CHECK(coffee_control_preinfusion_update(&core, "shot-a", 7, 0U, true,
        true, 1000U) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_direction_enabled(&core, COFFEE_DIR_LCC_TO_GICAR));
    CHECK(!coffee_control_direction_enabled(&core, COFFEE_DIR_GICAR_TO_LCC));
    CHECK(feed_lcc_at(&core, active_lcc, 1100U, &log) == 0 &&
          log.count == 1 && log.events[0].preinfusion_frame);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 1200U));
    CHECK((log.events[0].output[2] & 0x30U) == 0x30U);
    CHECK(coffee_control_validate_frame(&lcc, log.events[0].output, 5));

    CHECK(coffee_control_preinfusion_update(&core, "shot-a", 7, 0U, true,
        false, 1300U) == COFFEE_CONTROL_OK);
    CHECK(feed_lcc_at(&core, active_lcc, 1400U, &log) == 0 &&
          log.count == 1 && log.events[0].preinfusion_frame);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 1500U));
    CHECK((log.events[0].output[2] & 0x10U) == 0 &&
          (log.events[0].output[2] & 0x20U) != 0);
    CHECK(coffee_control_validate_frame(&lcc, log.events[0].output, 5));

    CHECK(coffee_control_preinfusion_stop_request(&core, "shot-a", 7,
        1600U) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_direction_enabled(&core, COFFEE_DIR_GICAR_TO_LCC));
    coffee_control_descriptor_t gicar = gicar_descriptor();
    uint8_t gicar_frame[COFFEE_CONTROL_MAX_FRAME_BYTES] = {0};
    make_frame(&gicar, gicar_frame, 11);
    set_builtin_signal(gicar_frame, COFFEE_BUILTIN_SIGNAL_BREW_BUTTON, false);
    fix_checksum(&gicar, gicar_frame);
    log.clock_us = 1700U;
    log.count = 0;
    CHECK(feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, gicar_frame, 0,
        gicar.length, &log) == 0 && log.count == 1 &&
        log.events[0].preinfusion_frame);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 1800U));
    CHECK(log.events[0].preinfusion_stop &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_BUTTON));
    CHECK(coffee_control_validate_frame(&gicar, log.events[0].output,
                                        gicar.length));
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 1900U));
    CHECK(builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_BUTTON));
    CHECK(!coffee_control_direction_enabled(&core, COFFEE_DIR_GICAR_TO_LCC));

    uint8_t stopped_lcc[5];
    make_idle_lcc(stopped_lcc, true);
    CHECK(feed_lcc_at(&core, stopped_lcc, 2000U, &log) == 0 &&
          log.count == 1 && log.events[0].preinfusion_frame);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2100U));
    CHECK((log.events[0].output[2] & 0x30U) == 0 &&
          !coffee_control_direction_enabled(&core,
              COFFEE_DIR_LCC_TO_GICAR));

    CHECK(coffee_control_preinfusion_update(&core, "shot-a", 7, 0U, false,
        false, 2200U) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_preinfusion_update(&core, "shot-b", 8, 0U, true,
        true, 2300U) == COFFEE_CONTROL_OK);
    CHECK(feed_lcc_at(&core, active_lcc, 2400U, &log) == 0 &&
          log.count == 1 && log.events[0].preinfusion_frame);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2500U));
    CHECK((log.events[0].output[2] & 0x30U) == 0x30U);
    CHECK(coffee_control_preinfusion_update(&core, "shot-b", 8, 0U, false,
        false, 2600U) == COFFEE_CONTROL_OK);
    return 0;
}

static int test_preinfusion_composes_plan_and_stop_edits(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    coffee_control_descriptor_t lcc = lcc_descriptor();
    coffee_control_descriptor_t gicar = gicar_descriptor();
    coffee_control_plan_t plan = one_direction_plan(&lcc,
        COFFEE_DIR_LCC_TO_GICAR);
    plan.enabled[COFFEE_DIR_GICAR_TO_LCC] = true;
    plan.descriptors[COFFEE_DIR_GICAR_TO_LCC] = gicar;
    coffee_control_rule_t *heater = &plan.rules[COFFEE_DIR_LCC_TO_GICAR][0];
    plan.rule_count[COFFEE_DIR_LCC_TO_GICAR] = 1;
    heater->id = 71;
    heater->direction = COFFEE_DIR_LCC_TO_GICAR;
    heater->action = COFFEE_CONTROL_ACTION_PATCH;
    heater->edit_mask[2] = 0x08U;
    heater->edit_value[2] = 0x08U;
    coffee_control_rule_t *gicar_edit =
        &plan.rules[COFFEE_DIR_GICAR_TO_LCC][0];
    plan.rule_count[COFFEE_DIR_GICAR_TO_LCC] = 1;
    gicar_edit->id = 72;
    gicar_edit->direction = COFFEE_DIR_GICAR_TO_LCC;
    gicar_edit->action = COFFEE_CONTROL_ACTION_PATCH;
    gicar_edit->edit_mask[8] = 0x04U;
    gicar_edit->edit_value[8] = 0x04U;
    CHECK(!open_with_plan(&core, &plan, 10));
    CHECK(coffee_control_preinfusion_update(&core, "shot-compose", 9, 0U,
        true, true, 1200U) == COFFEE_CONTROL_OK);

    uint8_t active_lcc[5];
    make_idle_lcc(active_lcc, false);
    set_builtin_signal(active_lcc, COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, true);
    set_builtin_signal(active_lcc, COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, true);
    fix_checksum(&lcc, active_lcc);
    event_log_t log = {0};
    CHECK(feed_lcc_at(&core, active_lcc, 2000U, &log) == 0 && log.count == 1);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2100U));
    CHECK((log.events[0].output[2] & 0x38U) == 0x38U &&
          log.events[0].rule_id == 71 &&
          coffee_control_validate_frame(&lcc, log.events[0].output, 5));

    CHECK(coffee_control_preinfusion_update(&core, "shot-compose", 9, 0U,
        true, false, 2200U) == COFFEE_CONTROL_OK);
    CHECK(feed_lcc_at(&core, active_lcc, 2300U, &log) == 0 && log.count == 1);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2400U));
    CHECK((log.events[0].output[2] & 0x38U) == 0x28U &&
          coffee_control_validate_frame(&lcc, log.events[0].output, 5));

    CHECK(coffee_control_preinfusion_update(&core, "shot-compose", 9, 0U,
        true, true, 2500U) == COFFEE_CONTROL_OK);
    CHECK(feed_lcc_at(&core, active_lcc, 2600U, &log) == 0 && log.count == 1);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2700U));
    CHECK((log.events[0].output[2] & 0x38U) == 0x38U);

    CHECK(coffee_control_preinfusion_stop_request(&core, "shot-compose", 9,
        2800U) == COFFEE_CONTROL_OK);
    uint8_t gicar_frame[18];
    make_frame(&gicar, gicar_frame, 14);
    set_builtin_signal(gicar_frame, COFFEE_BUILTIN_SIGNAL_BREW_BUTTON, false);
    fix_checksum(&gicar, gicar_frame);
    log.clock_us = 3000U;
    log.count = 0;
    CHECK(feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, gicar_frame, 0,
        sizeof(gicar_frame), &log) == 0 && log.count == 1);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 3100U));
    CHECK(log.events[0].preinfusion_stop &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_BUTTON) &&
          (log.events[0].output[8] & 0x04U) != 0 &&
          coffee_control_validate_frame(&gicar, log.events[0].output, 18));

    CHECK(feed_lcc_at(&core, active_lcc, 12000000U, &log) == 0 &&
          log.count == 1);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 12001000U));
    CHECK((log.events[0].output[2] & 0x30U) == 0x30U &&
          (log.events[0].output[2] & 0x08U) == 0 &&
          coffee_control_validate_frame(&lcc, log.events[0].output, 5));

    uint8_t stopped_lcc[5];
    make_idle_lcc(stopped_lcc, false);
    CHECK(feed_lcc_at(&core, stopped_lcc, 13000000U, &log) == 0 &&
          log.count == 1);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 13001000U));
    CHECK((log.events[0].output[2] & 0x30U) == 0 &&
          !coffee_control_inspect(&core).preinfusion_active &&
          coffee_control_validate_frame(&lcc, log.events[0].output, 5));
    return 0;
}

static int test_preinfusion_composes_service_edits(void) {
    static const char service_id[] = "preinfusion-service";
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    CHECK(coffee_control_open_with_role(&core, service_id, "runtime-a",
        "profile-a", 7, 1000U, 60000U, true) == COFFEE_CONTROL_OK);
    CHECK(claim_builtin_signal(&core, service_id, 81,
        COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST, 1100U, 10000U) ==
        COFFEE_CONTROL_OK);
    CHECK(claim_builtin_signal(&core, service_id, 82,
        COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON, 1100U, 10000U) ==
        COFFEE_CONTROL_OK);
    CHECK(program_builtin_signal(&core, service_id, 81,
        COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST, true, 1200U) ==
        COFFEE_CONTROL_OK);
    CHECK(program_builtin_signal(&core, service_id, 82,
        COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON, true, 1200U) ==
        COFFEE_CONTROL_OK);
    CHECK(coffee_control_preinfusion_update(&core, "service-shot", 10, 0U,
        true, true, 1300U) == COFFEE_CONTROL_OK);

    coffee_control_descriptor_t lcc = lcc_descriptor();
    uint8_t active_lcc[5];
    make_idle_lcc(active_lcc, false);
    set_builtin_signal(active_lcc, COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, true);
    set_builtin_signal(active_lcc, COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, true);
    fix_checksum(&lcc, active_lcc);
    event_log_t log = {0};
    CHECK(feed_lcc_at(&core, active_lcc, 2000U, &log) == 0 && log.count == 1 &&
          log.events[0].service_action && log.events[0].preinfusion_frame);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2100U));
    CHECK((log.events[0].output[2] & 0x38U) == 0x38U);
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);

    CHECK(coffee_control_preinfusion_update(&core, "service-shot", 10, 0U,
        true, false, 2200U) == COFFEE_CONTROL_OK);
    CHECK(program_builtin_signal(&core, service_id, 81,
        COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST, true, 2250U) ==
        COFFEE_CONTROL_OK);
    CHECK(feed_lcc_at(&core, active_lcc, 2300U, &log) == 0 && log.count == 1);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2400U));
    CHECK((log.events[0].output[2] & 0x38U) == 0x28U);
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);

    CHECK(coffee_control_preinfusion_update(&core, "service-shot", 10, 0U,
        true, true, 2500U) == COFFEE_CONTROL_OK);
    CHECK(program_builtin_signal(&core, service_id, 81,
        COFFEE_BUILTIN_SIGNAL_HEATER_REQUEST, true, 2550U) ==
        COFFEE_CONTROL_OK);
    CHECK(feed_lcc_at(&core, active_lcc, 2600U, &log) == 0 && log.count == 1);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 2700U));
    CHECK((log.events[0].output[2] & 0x38U) == 0x38U);
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);

    CHECK(coffee_control_preinfusion_stop_request(&core, "service-shot", 10,
        2800U) == COFFEE_CONTROL_OK);
    coffee_control_descriptor_t gicar = gicar_descriptor();
    uint8_t gicar_frame[18];
    make_frame(&gicar, gicar_frame, 20);
    set_builtin_signal(gicar_frame, COFFEE_BUILTIN_SIGNAL_BREW_BUTTON, false);
    set_builtin_signal(gicar_frame, COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON, false);
    fix_checksum(&gicar, gicar_frame);
    log.clock_us = 3000U;
    log.count = 0;
    CHECK(feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, gicar_frame, 0,
        sizeof(gicar_frame), &log) == 0 && log.count == 1 &&
        log.events[0].service_action && log.events[0].preinfusion_frame);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 3100U));
    CHECK(log.events[0].preinfusion_stop &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_BREW_BUTTON) &&
          builtin_signal_is_set(log.events[0].output,
              COFFEE_BUILTIN_SIGNAL_STEAM_BUTTON) &&
          coffee_control_validate_frame(&gicar, log.events[0].output, 18));
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    CHECK(feed_lcc_at(&core, active_lcc, 12000000U, &log) == 0 &&
          log.count == 1 && log.events[0].preinfusion_frame);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 12001000U));
    CHECK((log.events[0].output[2] & 0x30U) == 0x30U &&
          (log.events[0].output[2] & 0x08U) == 0);
    log.events[0].tx_succeeded = true;
    coffee_control_complete_event(&core, &log.events[0]);
    return 0;
}

static int test_preinfusion_reauthorization_rebuilds_owned_bits(void) {
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    coffee_control_descriptor_t lcc = lcc_descriptor();
    coffee_control_plan_t plan = one_direction_plan(&lcc,
        COFFEE_DIR_LCC_TO_GICAR);
    add_heater_patch(&plan, 91, 0x08U, 0);
    CHECK(!open_with_plan(&core, &plan, 10000U));
    CHECK(coffee_control_preinfusion_update(&core, "reauth-a", 31, 0U,
        true, false, 1100U) == COFFEE_CONTROL_OK);
    uint8_t active_lcc[5];
    make_idle_lcc(active_lcc, false);
    set_builtin_signal(active_lcc, COFFEE_BUILTIN_SIGNAL_BREW_PATH_PUMP, true);
    set_builtin_signal(active_lcc, COFFEE_BUILTIN_SIGNAL_BREW_PATH_VALVE, true);
    fix_checksum(&lcc, active_lcc);
    event_log_t log = {.clock_us = 1200U};
    CHECK(!feed_part(&core, COFFEE_DIR_LCC_TO_GICAR, active_lcc, 0, 5, &log));
    CHECK(log.count == 1 && log.events[0].preinfusion_frame &&
          coffee_control_authorize_event(&core, &log.events[0], 1300U));
    CHECK((log.events[0].output[2] & 0x38U) == 0x28U);

    CHECK(coffee_control_preinfusion_update(&core, "reauth-a", 31, 0U,
        false, false, 1400U) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 1500U));
    CHECK((log.events[0].output[2] & 0x38U) == 0x38U &&
          coffee_control_validate_frame(&lcc, log.events[0].output, 5));

    CHECK(coffee_control_preinfusion_update(&core, "reauth-b", 32, 0U,
        true, false, 1600U) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_authorize_event(&core, &log.events[0], 1700U));
    CHECK((log.events[0].output[2] & 0x38U) == 0x38U &&
          coffee_control_inspect(&core).preinfusion_active && coffee_control_inspect(&core).preinfusion_generation == 32);

    CHECK(coffee_control_preinfusion_stop_request(&core, "reauth-b", 32,
        1800U) == COFFEE_CONTROL_OK);
    coffee_control_descriptor_t gicar = gicar_descriptor();
    uint8_t gicar_frame[18];
    make_frame(&gicar, gicar_frame, 4);
    set_builtin_signal(gicar_frame, COFFEE_BUILTIN_SIGNAL_BREW_BUTTON, false);
    fix_checksum(&gicar, gicar_frame);
    log.clock_us = 1900U;
    log.count = 0;
    CHECK(!feed_part(&core, COFFEE_DIR_GICAR_TO_LCC, gicar_frame, 0, 18, &log));
    CHECK(log.count == 1 && coffee_control_authorize_event(&core,
        &log.events[0], 2000U) && log.events[0].preinfusion_stop &&
        builtin_signal_is_set(log.events[0].output,
            COFFEE_BUILTIN_SIGNAL_BREW_BUTTON));
    coffee_control_event_t stop_pulse = log.events[0];

    uint8_t stopped_lcc[5];
    make_idle_lcc(stopped_lcc, false);
    CHECK(feed_lcc_at(&core, stopped_lcc, 2100U, &log) == 0 &&
          log.count == 1 && coffee_control_authorize_event(&core,
              &log.events[0], 2200U) && !coffee_control_inspect(&core).preinfusion_active &&
          !coffee_control_inspect(&core).stop_pending);
    coffee_control_event_t old_off_frame = log.events[0];
    CHECK(coffee_control_authorize_event(&core, &stop_pulse, 2300U));
    CHECK((stop_pulse.output[1] & 0x08U) == 0 &&
          !stop_pulse.preinfusion_stop);

    CHECK(coffee_control_preinfusion_update(&core, "reauth-c", 33, 0U,
        true, true, 2400U) == COFFEE_CONTROL_OK);
    CHECK(coffee_control_inspect(&core).preinfusion_active && coffee_control_inspect(&core).preinfusion_generation == 33);
    CHECK(coffee_control_authorize_event(&core, &old_off_frame, 2450U));
    CHECK((old_off_frame.output[2] & 0x30U) == 0 &&
          coffee_control_inspect(&core).preinfusion_active && coffee_control_inspect(&core).preinfusion_generation == 33);
    CHECK(coffee_control_authorize_event(&core, &stop_pulse, 2500U));
    CHECK((stop_pulse.output[1] & 0x08U) == 0);
    CHECK(coffee_control_inspect(&core).preinfusion_active && coffee_control_inspect(&core).preinfusion_generation == 33);
    return 0;
}

int main(void) {
    CHECK(!test_descriptor_and_frame_validation());
    CHECK(!test_all_split_points_and_coalesced_both_formats());
    CHECK(!test_gicar_patch_preserves_original_ingress_observation());
    CHECK(!test_unknown_passthrough_and_malformed_suffix_rescan());
    CHECK(!test_masked_patch_replace_drop_and_checksum());
    CHECK(!test_generation_pinning_and_atomic_reject());
    CHECK(!test_midframe_one_shot_reservation_updates_active_generation());
    CHECK(!test_service_claims_compose_sequence_and_expire_independently());
    CHECK(!test_service_snapshot_is_pinned_at_frame_start());
    CHECK(!test_window_program_tracks_elapsed_time_and_candidate_snapshots());
    CHECK(!test_native_brew_path_and_heater_compose());
    CHECK(!test_window_cancel_and_reclaim_do_not_restore_old_duty());
    CHECK(!test_window_owner_and_session_expiry_clear_held_duty());
    CHECK(!test_reauthorization_preserves_live_contributions());
    CHECK(!test_after_frames_begins_after_acceptance_and_valid_frames());
    CHECK(!test_explicit_gicar_brew_mask_claim());
    CHECK(!test_brew_interception_forwards_cleaning_in_button_order());
    CHECK(!test_distinct_frame_descriptors_share_one_direction());
    CHECK(!test_service_claim_masks_are_composed_by_byte_offset());
    CHECK(!test_hold_lease_and_authorization_expiry());
    CHECK(!test_reopen_waits_for_retained_candidate_flush());
    CHECK(!test_one_shot_consumption_survives_updates());
    CHECK(!test_limited_rule_id_history_is_bounded_atomically());
    CHECK(!test_injection_boundary_deadline_and_partial_receipt());
    CHECK(!test_observation_overflow_is_counted_and_poll_is_bounded());
    CHECK(!test_request_ledger_session_scope_and_digest_comparison());
    CHECK(!test_startup_prime_lifecycle_and_safe_off_fence());
    CHECK(!test_startup_prime_claim_only_is_preempted_by_live_shot());
    CHECK(!test_startup_prime_service_role_and_owner_masks());
    CHECK(!test_preinfusion_native_path_and_scoped_stop());
    CHECK(!test_preinfusion_composes_plan_and_stop_edits());
    CHECK(!test_preinfusion_composes_service_edits());
    CHECK(!test_preinfusion_reauthorization_rebuilds_owned_bits());
    puts("PASS coffee control framing, plan, lease and action witnesses");
    return 0;
}
