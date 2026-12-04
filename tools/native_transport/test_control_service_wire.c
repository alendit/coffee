#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "control_core.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK failed at %s:%d: %s\n", \
                __FILE__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static int read_request(const char *path,
                        coffee_control_service_request_t *request) {
    uint8_t bytes[COFFEE_CONTROL_SERVICE_WIRE_MAX_BYTES];
    FILE *file = fopen(path, "rb");
    if (file == NULL) return 1;
    size_t length = fread(bytes, 1, sizeof(bytes), file);
    int extra = fgetc(file);
    fclose(file);
    if (extra != EOF || length == 0 ||
        !coffee_control_decode_service_request(bytes, length, request)) {
        return 1;
    }
    return 0;
}

static void make_lcc_frame(uint8_t frame[5]) {
    frame[0] = 0x80;
    frame[1] = 0x01;
    frame[2] = 0x40;
    frame[3] = 0x20;
    frame[4] = (uint8_t)((frame[0] + frame[1] + frame[2] + frame[3]) & 0x7f);
}

static int run_frame(coffee_control_core_t *core, const uint8_t frame[5],
                     uint64_t *clock_us, uint8_t expected_lights,
                     uint8_t expected_heater) {
    coffee_control_event_t event = {0};
    bool consumed = false;
    for (unsigned i = 0; i < 5; i++) {
        bool ready = coffee_control_feed_byte(core,
            COFFEE_DIR_LCC_TO_GICAR, frame[i], (*clock_us)++, &event,
            &consumed);
        if (i != 4) {
            if (ready || !consumed) return 1;
        } else if (!ready || !consumed) {
            return 1;
        }
    }
    bool valid = event.service_action && event.length == 5 &&
        memcmp(event.original, frame, 5) == 0 &&
        (event.output[2] & 0x07U) == expected_lights &&
        (event.output[2] & 0x08U) == expected_heater &&
        (event.output[2] & 0x70U) == (frame[2] & 0x70U) &&
        coffee_control_validate_frame(&event.descriptor, event.output, 5) &&
        coffee_control_authorize_event(core, &event, *clock_us);
    if (!valid) {
        fprintf(stderr,
            "frame mismatch action=%u length=%u output=%02x expected=%02x frame=%02x checksum=%d owners=%u remaining=%u\n",
            event.action, event.length, event.output[2],
            expected_lights | expected_heater, frame[2],
            coffee_control_validate_frame(&event.descriptor, event.output, 5),
            event.service_owner_count,
            core->validated_frames[COFFEE_DIR_LCC_TO_GICAR]);
        return 1;
    }
    return 0;
}

static int run_gicar_frame(coffee_control_core_t *core, uint64_t *clock_us) {
    coffee_control_descriptor_t descriptor = {0};
    descriptor.length = 18;
    descriptor.header = 0x81;
    descriptor.checksum_start = 0;
    descriptor.checksum_end = 16;
    descriptor.checksum_offset = 17;
    descriptor.checksum_mask = 0x7f;
    descriptor.hold_us = 25000;
    for (unsigned i = 1; i < 17; i++) descriptor.editable_mask[i] = 0x7f;
    uint8_t frame[18] = {0};
    frame[0] = descriptor.header;
    frame[17] = 0x01;
    coffee_control_event_t event = {0};
    bool consumed = false;
    for (unsigned i = 0; i < sizeof(frame); i++) {
        bool ready = coffee_control_feed_byte(core,
            COFFEE_DIR_GICAR_TO_LCC, frame[i], (*clock_us)++, &event,
            &consumed);
        if (i + 1U < sizeof(frame)) {
            if (ready || !consumed) return 1;
        } else if (!ready || !consumed) {
            return 1;
        }
    }
    bool valid = event.service_action && event.service_owner_count == 1 &&
        event.service_owner_ids[0] == 3 &&
        memcmp(event.original, frame, sizeof(frame)) == 0 &&
        (event.original[1] & 0x08U) == 0 &&
        (event.output[1] & 0x08U) != 0 &&
        coffee_control_validate_frame(&descriptor, event.output,
                                      sizeof(frame)) &&
        coffee_control_authorize_event(core, &event, *clock_us) &&
        (event.output[1] & 0x08U) != 0 &&
        coffee_control_authorize_event(core, &event, (*clock_us)++) &&
        (event.output[1] & 0x08U) != 0;
    if (!valid) {
        fprintf(stderr, "Python brew mask did not survive native authorization\n");
        return 1;
    }
    coffee_control_complete_event(core, &event);
    memset(&event, 0, sizeof(event));
    frame[1] = 0;
    frame[17] = 0x01;
    consumed = false;
    for (unsigned i = 0; i < sizeof(frame); i++) {
        bool ready = coffee_control_feed_byte(core,
            COFFEE_DIR_GICAR_TO_LCC, frame[i], (*clock_us)++, &event,
            &consumed);
        if (i + 1U < sizeof(frame)) {
            if (ready || !consumed) return 1;
        } else if (!ready || !consumed) {
            return 1;
        }
    }
    if (event.service_action || event.service_owner_count != 0 ||
        (event.output[1] & 0x08U) != 0 ||
        !coffee_control_validate_frame(&descriptor, event.output,
                                      sizeof(frame))) {
        fprintf(stderr, "auto-stop brew-button program was not one-shot\n");
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 7) {
        fprintf(stderr, "expected six Python-produced service requests\n");
        return 2;
    }
    coffee_control_core_t core;
    coffee_control_core_init(&core);
    if (coffee_control_open(&core, "wire-session", "runtime-a", "profile-a",
                            7, 1000, 60000) != COFFEE_CONTROL_OK) {
        fprintf(stderr, "control session did not open\n");
        return 1;
    }
    uint32_t auto_stop_owner_id = 0;
    for (int i = 1; i < argc; i++) {
        coffee_control_service_request_t *request =
            malloc(sizeof(*request));
        if (request == NULL || read_request(argv[i], request)) {
            free(request);
            fprintf(stderr, "Python service wire did not decode: %s\n", argv[i]);
            return 1;
        }
        if (request->auto_stop) {
            CHECK(request->owner_id == 3 &&
                  request->auto_stop_run_generation == 3 &&
                  request->auto_stop_lifecycle_epoch == 5 &&
                  strcmp(request->auto_stop_shot_id, "pinoro-shot") == 0 &&
                  request->direction == COFFEE_DIR_GICAR_TO_LCC &&
                  !request->repeat && !request->hold &&
                  request->step_count == 1 &&
                  request->steps[0].duration_frames == 1);
            auto_stop_owner_id = request->owner_id;
        }
        coffee_control_result_t result = coffee_control_apply_service_request(
            &core, "wire-session", request, 1000U + (uint64_t)i, NULL);
        free(request);
        if (result != COFFEE_CONTROL_OK) {
            fprintf(stderr, "Python service request rejected: %d\n", result);
            return 1;
        }
    }
    CHECK(auto_stop_owner_id == 3);
    uint8_t frame[5];
    make_lcc_frame(frame);
    uint64_t clock_us = 2000;
    CHECK(!run_frame(&core, frame, &clock_us, 0x01, 0x08));
    CHECK(!run_frame(&core, frame, &clock_us, 0x04, 0x08));
    CHECK(!run_frame(&core, frame, &clock_us, 0x02, 0x08));
    CHECK(!run_gicar_frame(&core, &clock_us));
    puts("PASS Python signal claims and frame schedule execute natively");
    return 0;
}
