// Compare durable bytes, operation order, selected slot and restart outcome
// when each combination of the six possible physical operations fails.
#include "usb_ota_poc.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef coffee_usb_ota_poc_record_t Record;
typedef coffee_usb_ota_poc_upload_t Upload;
extern bool upstream_coffee_usb_ota_poc_record_init(Record *, uint32_t, const char *, const char *);
extern bool upstream_coffee_usb_ota_poc_begin_upload(
    Record *, uint32_t, const char *, const char *, bool, Upload *);
extern bool upstream_coffee_usb_ota_poc_finish_upload(
    Record *, const Upload *, uint32_t, const char *, const char *);
extern void upstream_coffee_usb_ota_poc_seal(Record *);
extern coffee_usb_ota_poc_recovery_result_t upstream_coffee_usb_ota_poc_recovery_step(
    Record *, const coffee_usb_ota_poc_recovery_ops_t *, void *);
extern coffee_usb_ota_poc_confirm_action_t upstream_coffee_usb_ota_poc_confirm(
    const Record *, const char *, Record *);

typedef struct {
    unsigned failures, count, saves;
    char operations[6];
    Record stored[2];
} Trace;

static bool event(Trace *trace, char op) {
    assert(trace->count < sizeof(trace->operations));
    trace->operations[trace->count] = op;
    return !(trace->failures & (1u << trace->count++));
}
static bool persist(void *context, const Record *record) {
    Trace *trace = context;
    assert(trace->saves < 2);
    trace->stored[trace->saves++] = *record;
    return event(trace, 'P');
}
static bool write_image(void *context, uint8_t slot, const coffee_usb_ota_poc_slot_t *id) {
    assert(slot < 2 && id->size_bytes);
    return event(context, '0' + slot);
}
static bool select_main(void *context) { return event(context, 'S'); }

int main(void) {
    char first[65] = {0}, second[65] = {0};
    memset(first, 'A', 64);
    memset(second, 'b', 64);
    Record upstream, port;
    assert(upstream_coffee_usb_ota_poc_record_init(&upstream, 4096, second, first));
    assert(coffee_usb_ota_poc_record_init(&port, 4096, second, first));
    assert(!memcmp(&port, &upstream, sizeof(port)));
    Upload old, upload;
    assert(upstream_coffee_usb_ota_poc_begin_upload(&upstream, 8192, first, second, false, &old));
    assert(coffee_usb_ota_poc_begin_upload(&port, 8192, first, second, false, &upload));
    assert(!memcmp(&port, &upstream, sizeof(port)) && !memcmp(&old, &upload, sizeof(old)));
    assert(upstream_coffee_usb_ota_poc_finish_upload(&upstream, &old, 8192, first, second));
    assert(coffee_usb_ota_poc_finish_upload(&port, &upload, 8192, first, second));
    assert(!memcmp(&port, &upstream, sizeof(port)));

    const coffee_usb_ota_poc_recovery_ops_t ops = {persist, write_image, select_main};
    const uint32_t generations[] = {3, UINT32_MAX-1, UINT32_MAX};
    unsigned runs = 0;
    for (unsigned g=0; g<3; ++g)
    for (unsigned good=0; good<2; ++good)
    for (unsigned state=1; state<=4; ++state)
    for (unsigned fail=0; fail<=1; ++fail)
    for (unsigned mask=0; mask<64; ++mask) {
        Record a = upstream;
        a.generation = generations[g];
        a.state = state;
        a.good_slot = good;
        a.fail_candidate_boot = fail;
        upstream_coffee_usb_ota_poc_seal(&a);
        Record b = a;
        Trace before = {.failures=mask}, after = {.failures=mask};
        assert(upstream_coffee_usb_ota_poc_recovery_step(&a, &ops, &before) ==
               coffee_usb_ota_poc_recovery_step(&b, &ops, &after));
        assert(!memcmp(&a, &b, sizeof(a)));
        assert(before.count == after.count && before.saves == after.saves);
        assert(!memcmp(before.operations, after.operations, before.count));
        assert(!memcmp(before.stored, after.stored, before.saves * sizeof(a)));
        for (unsigned id=0; id<2; ++id) {
            Record original = {0}, current = {0};
            const char *release = id ? second : first;
            assert(upstream_coffee_usb_ota_poc_confirm(&a, release, &original) ==
                   coffee_usb_ota_poc_confirm(&b, release, &current));
            assert(!memcmp(&original, &current, sizeof(current)));
        }
        ++runs;
    }
    printf("PASS USB recovery and confirmation, %u failure traces\n", runs);
}
