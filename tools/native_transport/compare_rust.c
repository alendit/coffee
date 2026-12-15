/* Compile with python -m tools.check_rust_parity. Both implementations see
 * identical input. Compare observable state independently of the private layouts. */
#include "bookoo_scale.h"
#include "bookoo_scale_lifecycle.h"
#include "bookoo_scale_timer.h"
#include "brew_output_stop_decision.h"
#include "brew_pid.h"
#include "control_probe.h"
#include "builtin_protocol.h"
#include "pressure_sensor.h"
#include "transport_core.h"
#include "temperature_learning.h"

#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define REFERENCE(name) extern __typeof__(name) upstream_##name
REFERENCE(coffee_brew_pid_step);
REFERENCE(coffee_brew_output_stop_calculate);
REFERENCE(coffee_pressure_decode_conversion);
REFERENCE(coffee_pressure_acquisition_init);
REFERENCE(coffee_pressure_acquisition_step);
REFERENCE(coffee_pressure_acquisition_next_wakeup_us);
REFERENCE(coffee_scale_decode_frame);
REFERENCE(coffee_scale_parse_advertisement);
REFERENCE(coffee_scale_lifecycle_transition);
REFERENCE(coffee_bookoo_timer_begin);
REFERENCE(coffee_bookoo_timer_start);
REFERENCE(coffee_bookoo_timer_end);
REFERENCE(coffee_bookoo_timer_next_command);
REFERENCE(coffee_bookoo_timer_mark_submitted);
REFERENCE(coffee_bookoo_timer_complete);
REFERENCE(coffee_bookoo_timer_expire);
REFERENCE(coffee_bookoo_timer_connection_lost);
REFERENCE(coffee_control_core_init);
REFERENCE(coffee_control_open_with_role);
REFERENCE(coffee_control_service_claim);
REFERENCE(coffee_control_service_program_window);
REFERENCE(coffee_control_service_cancel);
REFERENCE(coffee_control_publish);
REFERENCE(coffee_control_feed_byte);
REFERENCE(coffee_control_authorize_event);
REFERENCE(coffee_control_complete_event);
REFERENCE(coffee_control_decode_plan);
REFERENCE(coffee_control_decode_service_request);
REFERENCE(coffee_control_request_ledger_reset);
REFERENCE(coffee_control_request_begin);
REFERENCE(coffee_capture_record_jsonl);
REFERENCE(coffee_temperature_model_fit_reset);
REFERENCE(coffee_temperature_model_fit_observe);
REFERENCE(coffee_temperature_model_fit_finish);

static uint32_t seed = 596425;
static uint32_t next_word(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static float unit(void) { return (float)(next_word() % 10001) / 10000; }

static void random_bytes(void *out, size_t count) {
    uint8_t *bytes = out;
    for (size_t i = 0; i < count; ++i) bytes[i] = (uint8_t)next_word();
}

static void brew(void) {
    coffee_brew_pid_state_t a = {0}, b = {0};
    uint64_t time = 0;
    for (int i = 0; i < 1000000; ++i) {
        if (i % 100 == 0) {
            a = (coffee_brew_pid_state_t){0};
            b = a;
        }
        time += next_word() % 500001;
        coffee_brew_pid_config_t cfg = {94.0f, .2f, .07f, 12, 10, 2};
        coffee_brew_pid_input_t input = {
            time, 103.0f + 2.0f * unit(), unit(), unit(), 2 * unit() - 0.5f,
            unit(), next_word() % 2, next_word() % 2
        };
        if (i % 9 == 0) input.sample_rx_us = 0;
        if (i % 11 == 0) input.idle_duty = NAN;
        coffee_brew_pid_output_t l = {0}, r = {0};
        int rc = upstream_coffee_brew_pid_step(&a, &cfg, &input, &l);
        assert(rc == coffee_brew_pid_step(&b, &cfg, &input, &r));
        /* Ignore trailing state padding. Compare floats bit for bit. */
        assert(!memcmp(&a, &b, offsetof(coffee_brew_pid_state_t, initialized) + 1));
        assert(!memcmp(&l, &r, sizeof l));

        coffee_brew_output_stop_decision_t one, two;
        uint32_t bits = next_word();
        float grams;
        memcpy(&grams, &bits, sizeof grams);
        if (i % 2 == 0) grams = unit() * 100;
        int32_t flow = (int32_t)(next_word() % 1800) - 400;
        int32_t output = next_word() % 10001;
        int32_t runout = (int32_t)next_word(), learned = (int32_t)next_word();
        uint32_t delay = next_word();
        bool target = next_word() % 8, delta = next_word() % 4, matched = next_word() % 4;
        upstream_coffee_brew_output_stop_calculate(target, grams, delta, output, flow,
            matched, runout, delay, learned, &one);
        coffee_brew_output_stop_calculate(target, grams, delta, output, flow,
            matched, runout, delay, learned, &two);
        assert(!memcmp(&one, &two, sizeof one));
    }
    puts("PASS 1,000,000 stateful PID steps and 1,000,000 output-stop predictions");
}

static void thermal_fit(void) {
    unsigned accepted = 0;
    for (unsigned trial = 0; trial < 10000; ++trial) {
        coffee_temperature_model_fit_workspace_t a, b;
        uint32_t delay = (trial % 13) * 1000;
        upstream_coffee_temperature_model_fit_reset(&a, delay, 8000000);
        coffee_temperature_model_fit_reset(&b, delay, 8000000);
        uint64_t now = 0;
        for (unsigned index = 0; index < 96; ++index) {
            now += 500000 + next_word() % 600001;
            coffee_shot_thermal_sample_t sample = {
                .phase = 1 + index / 24,
                .lost_before = trial % 17 == 0 && index == 30,
                .heater_request_valid = index % 7 != 0,
                .heater_owner_id = 1,
                .heater_request_permille = next_word() % 1001,
                .heater_actual_valid = trial % 23 != 0,
                .heater_actual_permille = next_word() % 1001,
                .sensor_temperature_valid = 1, .display_offset_valid = 1,
                .sensor_temperature_milli_c = 82000 + index * 120 + next_word() % 500,
                .water_load_valid = 1,
                .water_load_milli_g_s = next_word() % 5001,
            };
            if (trial % 11 == 0 && index == 60) now += 2000001;
            upstream_coffee_temperature_model_fit_observe(&a, now, &sample);
            coffee_temperature_model_fit_observe(&b, now, &sample);
            assert(!memcmp(&a, &b, sizeof a));
        }
        coffee_temperature_model_fit_t x = {0}, y = {0};
        bool ok = upstream_coffee_temperature_model_fit_finish(&a, &x);
        assert(coffee_temperature_model_fit_finish(&b, &y) == ok);
        assert(!memcmp(&x, &y, sizeof x));
        accepted += ok;
    }
    assert(accepted > 0 && accepted < 10000);
    printf("PASS 960,000 thermal updates and 10,000 fits (%u accepted)\n", accepted);
}

static void pressure(void) {
    for (unsigned i = 0; i < 65536; ++i) {
        uint8_t input[3] = {i >> 8, i, 0};
        int16_t code = 0, r_code = 0;
        int32_t uv = 0, pressure = 0, r_uv = 0, r_pressure = 0;
        bool ok = false, r_ok = false;
        assert(upstream_coffee_pressure_decode_conversion(input, &r_code, &r_uv, &r_pressure, &r_ok));
        assert(coffee_pressure_decode_conversion(input, &code, &uv, &pressure, &ok));
        assert(uv == r_uv && code == r_code && pressure == r_pressure && ok == r_ok);
        input[2] = 0x80;
        assert(!upstream_coffee_pressure_decode_conversion(input, &r_code, &r_uv, &r_pressure, &r_ok));
        assert(!coffee_pressure_decode_conversion(input, &code, &uv, &pressure, &ok));
    }
    puts("PASS 65,536 ready and 65,536 busy ADC conversions");
}

static int32_t start_adc(void *ctx) {
    return *(const int32_t *)ctx;
}

static int32_t read_adc(void *ctx, uint8_t bytes[3]) {
    bytes[0] = 0x0f;
    bytes[1] = 0xa0;
    bytes[2] = 0x1c;
    return *(const int32_t *)ctx;
}

static void pressure_faults(void) {
    coffee_pressure_acquisition_t a, b;
    upstream_coffee_pressure_acquisition_init(&a);
    coffee_pressure_acquisition_init(&b);
    // Alternate repeated and changing failures with recovery, missing
    // callbacks and bus suspensions. A timeout is distinct from a driver code.
    const int32_t results[] = {-1, -1, 0x107, 0, -1, 0, 0x107, 0, 0, INT32_MIN, 0, 0};
    uint64_t now = 1;
    unsigned events = 0, samples = 0;
    for (unsigned i = 0; i < 100000; ++i) {
        int32_t code = results[i % (sizeof results / sizeof *results)];
        coffee_pressure_io_t io = {&code, i % 23 ? start_adc : NULL, i % 29 ? read_adc : NULL};
        const bool bus = i % 37 != 0;
        coffee_pressure_event_t x, y;
        coffee_pressure_status_t s, t;
        bool emitted = upstream_coffee_pressure_acquisition_step(&a, &io, bus, now, &x, &s);
        assert(coffee_pressure_acquisition_step(&b, &io, bus, now, &y, &t) == emitted);
        assert(x.kind == y.kind && x.reason == y.reason && x.sequence == y.sequence);
        assert(x.i2c_operation == y.i2c_operation && x.i2c_error_code == y.i2c_error_code);
        assert(s.state == t.state && s.consecutive_errors == t.consecutive_errors);
        assert(s.quality_flags == t.quality_flags && s.sample_fresh == t.sample_fresh);
        assert(s.i2c.start_errors == t.i2c.start_errors && s.i2c.read_errors == t.i2c.read_errors);
        assert(s.i2c.last_operation == t.i2c.last_operation &&
               s.i2c.last_error_code == t.i2c.last_error_code &&
               s.i2c.last_error_us == t.i2c.last_error_us);
        assert(upstream_coffee_pressure_acquisition_next_wakeup_us(&a) ==
               coffee_pressure_acquisition_next_wakeup_us(&b));
        events += emitted;
        samples += x.kind == COFFEE_PRESSURE_EVENT_SAMPLE;
        now += i % 31 ? COFFEE_PRESSURE_SAMPLE_PERIOD_US : COFFEE_PRESSURE_CONVERSION_TIMEOUT_US;
    }
    assert(a.i2c.start_errors && a.i2c.read_errors && samples && events > samples);
    printf("PASS 100,000 pressure acquisition steps (%u events, %u samples)\n", events, samples);
}

static void scale(void) {
    for (int i = 0; i < 100000; ++i) {
        uint8_t data[31];
        random_bytes(data, sizeof data);
        data[0] = 3;
        data[1] = 11;
        data[5] = 1 + next_word() % 2;
        data[6] = next_word() & 1 ? '+' : '-';
        data[10] = next_word() & 1 ? '+' : '-';
        data[13] = next_word() % 101;
        data[19] = 0;
        for (size_t j = 0; j < 19; ++j) data[19] ^= data[j];
        if (i % 3 == 0) data[next_word() % 20] ^= 1;
        size_t length = i % 4 == 0 ? next_word() % 31 : 20;
        coffee_scale_decoded_t a, b;
        bool valid = upstream_coffee_scale_decode_frame(data, length, &a);
        assert(coffee_scale_decode_frame(data, length, &b) == valid);
        assert(!memcmp(&a, &b, sizeof a));

        random_bytes(data, sizeof data);
        if (i % 2) {
            data[0] = 3;
            data[1] = 3;
            data[2] = 0xfe;
            data[3] = 0x0f;
            data[4] = 1 + next_word() % 26;
            data[5] = 9;
        }
        bool left = false, right = false;
        char x[32] = {0}, y[32] = {0};
        size_t capacity = 1 + next_word() % sizeof x;
        valid = upstream_coffee_scale_parse_advertisement(data, sizeof data, x, capacity, &left);
        assert(coffee_scale_parse_advertisement(data, sizeof data, y, capacity, &right) == valid);
        assert(left == right && !strncmp(x, y, capacity));
    }
    puts("PASS 100,000 scale frames and 100,000 BLE advertisements");
}

static void scale_ownership(void) {
    for (unsigned from = 0; from <= COFFEE_SCALE_FAILED; from++) {
        for (unsigned to = 0; to <= COFFEE_SCALE_FAILED; to++) {
            coffee_scale_lifecycle_t a = {.state = from, .reconnect_attempts = 2}, b = a;
            bool accepted = upstream_coffee_scale_lifecycle_transition(&a, to, COFFEE_SCALE_STAGE_SCAN);
            assert(accepted == coffee_scale_lifecycle_transition(&b, to, COFFEE_SCALE_STAGE_SCAN));
            assert(a.state == b.state && a.stage == b.stage && a.error_code == b.error_code);
            assert(a.reconnect_attempts == b.reconnect_attempts);
        }
    }
    const uint8_t address[6] = {6, 5, 4, 3, 2, 1};
    for (unsigned i = 0; i < 10000; ++i) {
        coffee_bookoo_timer_owner_t a = {0}, b = {0};
        a.next_request_id = b.next_request_id = i % 2 ? UINT32_MAX : i;
        coffee_bookoo_timer_event_t event = {.phase = COFFEE_BOOKOO_TIMER_PHASE_SHOT_START,
            .flags = 1, .shot_start_us = 100, .phase_boundary_us = 100, .phase_at_us = 105,
            .lifecycle_epoch = i, .shot_id = "fixture"};
        assert(upstream_coffee_bookoo_timer_begin(&a, &event, 50, 1, 0, address, 105, 80));
        assert(coffee_bookoo_timer_begin(&b, &event, 50, 1, 0, address, 105, 80));
        for (unsigned step = 0; step < 24; ++step) {
            uint64_t now = 110 + 10 * step;
            event.phase_at_us = event.phase_boundary_us = now;
            uint8_t command = upstream_coffee_bookoo_timer_next_command(&a);
            assert(command == coffee_bookoo_timer_next_command(&b));
            unsigned action = next_word() % 16;
            if (action < 3) {
                event.phase = COFFEE_BOOKOO_TIMER_PHASE_START;
                event.flags = 0;
                assert(upstream_coffee_bookoo_timer_start(&a, &event) == coffee_bookoo_timer_start(&b, &event));
            } else if (action < 5) {
                event.phase = COFFEE_BOOKOO_TIMER_PHASE_END;
                event.flags = 0;
                assert(upstream_coffee_bookoo_timer_end(&a, &event, now, 80) ==
                       coffee_bookoo_timer_end(&b, &event, now, 80));
            } else if (action == 5) {
                upstream_coffee_bookoo_timer_connection_lost(&a, 1, -3);
                coffee_bookoo_timer_connection_lost(&b, 1, -3);
            } else if (action < 8) {
                assert(upstream_coffee_bookoo_timer_expire(&a, now) ==
                       coffee_bookoo_timer_expire(&b, now));
            } else if (command) {
                assert(upstream_coffee_bookoo_timer_mark_submitted(&a, command, now, 80));
                assert(coffee_bookoo_timer_mark_submitted(&b, command, now, 80));
            } else {
                uint8_t pending = a.inflight_command;
                int status = action == 8 ? -1 : action == 9 ? 1 : 0;
                assert(upstream_coffee_bookoo_timer_complete(&a, pending, status, now) ==
                       coffee_bookoo_timer_complete(&b, pending, status, now));
            }
            assert(!memcmp(&a, &b, sizeof a));
        }
    }
    puts("PASS all 144 lifecycle transitions and 10,000 scale timer sequences");
}

static void capture(void) {
    for (int n = 0; n < 100000; ++n) {
        coffee_capture_record_t rec;
        random_bytes(&rec, sizeof rec);
        rec.direction = next_word() % 2;
        rec.origin = next_word() % 3;
        rec.record_type = next_word() % 3;
        rec.control_action = next_word() % 5;
        rec.length = next_word() % 64 + 1;
        rec.output_length = next_word() % 65;
        rec.control_owner_count = next_word() % 10;
        memset(rec.control_session_id, 'b', sizeof rec.control_session_id);
        rec.control_session_id[next_word() % 64] = 0;
        if (n % 7 == 0) rec.rx_read_us = 0;
        char a[2048], b[2048];
        size_t written = upstream_coffee_capture_record_jsonl(
            &rec, "machine", "0123456789abcdef", "20261215112356", "abcdef01234567", a, sizeof a);
        assert(written > 0 && written < sizeof a);
        size_t caps[] = {sizeof b, written + 1, written, written - 1, next_word() % (written + 2)};
        for (size_t k = 0; k < sizeof caps / sizeof caps[0]; ++k) {
            size_t cap = caps[k];
            memset(b, 0x55, sizeof b);
            size_t w = coffee_capture_record_jsonl(
                &rec, "machine", "0123456789abcdef", "20261215112356", "abcdef01234567", b, cap);
            assert(w == (written < cap ? written : 0));
            assert(!w || !memcmp(a, b, w + 1));
            assert(cap == sizeof b || b[cap] == 0x55);
        }
    }
    puts("PASS 100,000 JSONL records with 500,000 capacity and canary checks");
}

/* Exercise versioned wire inputs through the two independent decoders.
 * Corrupt every bit and try every truncation, including the complete input. */
static void check_packet(const uint8_t *packet, size_t length, bool service) {
    uint8_t copy[128];
    assert(length <= sizeof copy);
    for (size_t i = 0; i <= 9 * length; ++i) {
        memcpy(copy, packet, length);
        size_t n = i <= length ? i : length;
        if (i > length) {
            size_t bit = i - length - 1;
            copy[bit / 8] ^= (uint8_t)(1U << (bit % 8));
        }
        bool accepted;
        if (service) {
            coffee_control_service_request_t a, b;
            accepted = upstream_coffee_control_decode_service_request(copy, n, &a);
            assert(accepted == coffee_control_decode_service_request(copy, n, &b));
            assert(!accepted || !memcmp(&a, &b, sizeof a));
        } else {
            coffee_control_plan_t a, b;
            accepted = upstream_coffee_control_decode_plan(copy, n, &a);
            assert(accepted == coffee_control_decode_plan(copy, n, &b));
            assert(!accepted || !memcmp(&a, &b, sizeof a));
        }
        if (i == length) assert(accepted);
    }
}

static void control(void) {
    const uint8_t plan[] = {
        'C','C','P','1', 1,
        5,0x80,0,3,4,0x7f,0x88,0x13,0,0, 0,127,127,127,0, 2,
        1,0,0,0, 1,1, 0,0,8,0,0, 0,0,8,0,0, 0,0,8,0,0, 0,0,0,0,0,
        2,0,0,0, 2,0, 0,0,0,0,0, 0,0,0,0,0, 0x80,1,2,3,6, 0
    };
    const uint8_t claim[] = {
        'C','S','G','1', 1, 42,0,0,0, 100,0,0,0, 1,
        5,0x80,0,3,4,0x7f,0x88,0x13,0,0, 0,127,127,127,0, 0,0,8,0,0, 0
    };
    const uint8_t program[] = {
        'C','S','G','1', 2, 42,0,0,0, 0, 2,0,0,0, 4,1,
        5,0x80,0,3,4,0x7f,0x88,0x13,0,0, 0,127,127,127,0,
        2,0,0,0, 0,0,8,0,0, 2,0,0,0, 4,0,0,0, 4,'s','h','o','t'
    };
    check_packet(plan, sizeof plan, false);
    check_packet(claim, sizeof claim, true);
    check_packet(program, sizeof program, true);

    coffee_control_request_ledger_t left, right;
    assert(upstream_coffee_control_request_ledger_reset(&left, "session"));
    assert(coffee_control_request_ledger_reset(&right, "session"));
    for (uint32_t i = 1; i <= 100000; ++i) {
        const char *session = i % 23 == 0 ? "stale" : "session";
        uint32_t id = i % 3 == 0 ? i : i - (next_word() % 80) % i;
        uint8_t fingerprint[32] = {(uint8_t)id, i % 11 == 0};
        coffee_control_request_receipt_t *a, *b;
        int result = upstream_coffee_control_request_begin(&left, session, 2, id, fingerprint, &a);
        assert(result == coffee_control_request_begin(&right, session, 2, id, fingerprint, &b));
        assert((a == NULL) == (b == NULL));
        if (a) {
            assert(a - left.receipts == b - right.receipts);
            a->bytes_enqueued = b->bytes_enqueued = (uint16_t)i;
        }
        assert(!memcmp(&left, &right, sizeof left));
    }
    puts("PASS control packet bit flips, truncations and 100,000 request ledger transitions");
}

/* Each run starts a new session. One pass publishes a rule, the other
 * drives an elapsed-time heater window and cancels it between bytes. */
static void replay(bool service) {
    coffee_control_core_t a, b;
    upstream_coffee_control_core_init(&a);
    coffee_control_core_init(&b);
    const char *id = "captured";
    assert(upstream_coffee_control_open_with_role(&a, id, "boot", "profile", 1,
                                                1, 60000, service) == COFFEE_CONTROL_OK);
    assert(coffee_control_open_with_role(&b, id, "boot", "profile", 1,
                                       1, 60000, service) == COFFEE_CONTROL_OK);
    coffee_control_plan_t plan = {0};
    for (unsigned d = 0; d < 2; ++d) {
        const coffee_builtin_frame_descriptor_t *src =
            coffee_builtin_frame_descriptor((coffee_builtin_frame_id_t)d);
        coffee_control_descriptor_t *dst = &plan.descriptors[d];
        plan.enabled[d] = true;
        dst->length = src->length;
        dst->header = src->header;
        dst->checksum_start = src->checksum_start;
        dst->checksum_end = src->checksum_end;
        dst->checksum_offset = src->checksum_offset;
        dst->checksum_mask = src->checksum_mask;
        dst->hold_us = src->hold_us;
        memcpy(dst->editable_mask, src->editable_mask, src->length);
    }
    if (service) {
        const bool enabled[] = {true, false};
        const uint8_t masks[2][64] = {{0, 0, 8}};
        assert(upstream_coffee_control_service_claim(&a, id, 11, enabled, plan.descriptors,
                                                    masks, 2, 60000) == COFFEE_CONTROL_OK);
        assert(coffee_control_service_claim(&b, id, 11, enabled, plan.descriptors,
                                           masks, 2, 60000) == COFFEE_CONTROL_OK);
        assert(upstream_coffee_control_service_program_window(&a, id, 11, 0, 3,
            250000, 89000, 2, 8, 3) == COFFEE_CONTROL_OK);
        assert(coffee_control_service_program_window(&b, id, 11, 0, 3,
            250000, 89000, 2, 8, 3) == COFFEE_CONTROL_OK);
    } else {
        plan.rule_count[0] = 1;
        coffee_control_rule_t *rule = &plan.rules[0][0];
        rule->id = 12;
        rule->max_applications = 37;
        rule->action = COFFEE_CONTROL_ACTION_PATCH;
        rule->edit_mask[2] = 8;
        assert(upstream_coffee_control_publish(&a, id, &plan, 0, 2, NULL) == COFFEE_CONTROL_OK);
        assert(coffee_control_publish(&b, id, &plan, 0, 2, NULL) == COFFEE_CONTROL_OK);
    }

    unsigned events = 0, bytes = 0;
    for (;;) {
        uint64_t now;
        assert(fread(&now, sizeof now, 1, stdin) == 1);
        if (!now) break;
        int direction = getchar(), value = getchar();
        assert(direction == 0 || direction == 1);
        assert(value >= 0);
        ++bytes;
        if (service && bytes == 2049) {
            char session[COFFEE_CONTROL_SESSION_ID_BYTES];
            assert(coffee_control_active_session(&b, session) && !strcmp(session, id));
            assert(upstream_coffee_control_service_cancel(&a, id,
                                                        11, now) == COFFEE_CONTROL_OK);
            assert(coffee_control_service_cancel(&b, session,
                                               11, now) == COFFEE_CONTROL_OK);
        }
        bool left, right;
        unsigned retries = 0;
        do {
            assert(++retries <= COFFEE_CONTROL_MAX_FRAME_BYTES + 2);
            coffee_control_event_t x, y;
            bool ready = upstream_coffee_control_feed_byte(&a, direction, value, now, &x, &left);
            assert(ready == coffee_control_feed_byte(&b, direction, value, now, &y, &right));
            assert(left == right && !memcmp(&x, &y, sizeof x));
            if (!ready) continue;
            ++events;
            bool authorized = upstream_coffee_control_authorize_event(&a, &x, now + 42);
            assert(authorized == coffee_control_authorize_event(&b, &y, now + 42));
            assert(!memcmp(&x, &y, sizeof x));
            x.tx_succeeded = y.tx_succeeded = authorized;
            upstream_coffee_control_complete_event(&a, &x);
            coffee_control_complete_event(&b, &y);
        } while (!left);
        const control_probe_t original = upstream_control_inspect(&a);
        const control_probe_t port = coffee_control_inspect(&b);
        assert(!memcmp(&original, &port, sizeof port));
    }
    assert(events && bytes > 2049);
    printf("PASS %s replay, %u bytes and %u events\n", service ? "service" : "plan", bytes, events);
}

int main(void) {
    replay(false);
    replay(true);
    puts("Replaying dropped, duplicated and damaged data");
    replay(false);
    replay(true);
    control();
    brew();
    pressure();
    pressure_faults();
    scale();
    capture();
    scale_ownership();
    thermal_fit();
    return 0;
}
