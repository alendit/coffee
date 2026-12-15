/* Compile with python -m tools.check_rust_parity. Both implementations see
 * identical data and C headers, including the layout of caller-owned state. */
#include "bookoo_scale.h"
#include "brew_output_stop_decision.h"
#include "brew_pid.h"
#include "control_core.h"
#include "pressure_sensor.h"
#include "transport_core.h"

#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define REFERENCE(name) extern __typeof__(name) upstream_##name
REFERENCE(coffee_brew_pid_step);
REFERENCE(coffee_brew_output_stop_calculate);
REFERENCE(coffee_pressure_decode_conversion);
REFERENCE(coffee_scale_decode_frame);
REFERENCE(coffee_scale_parse_advertisement);
REFERENCE(coffee_control_decode_plan);
REFERENCE(coffee_control_decode_service_request);
REFERENCE(coffee_control_request_ledger_reset);
REFERENCE(coffee_control_request_begin);
REFERENCE(coffee_capture_record_jsonl);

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

int main(void) {
    control();
    brew();
    pressure();
    scale();
    capture();
    return 0;
}
