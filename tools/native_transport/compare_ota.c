// Compare durable state and the complete ordered platform trace. A cut at
// each operation checks that no later action runs after a failed write.
#include "ota_transaction.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

extern __typeof__(coffee_ota_recovery_step) upstream_coffee_ota_recovery_step;
extern __typeof__(coffee_ota_confirm_running_main) upstream_coffee_ota_confirm_running_main;

typedef struct {
    unsigned count, fail;
    unsigned action[8];
    coffee_ota_record_t records[8];
} Trace;

static bool step(void *context, unsigned code, const coffee_ota_record_t *record) {
    Trace *trace = context;
    assert(trace->count < 8);
    trace->action[trace->count] = code;
    if (record) trace->records[trace->count] = *record;
    return ++trace->count != trace->fail;
}
static bool persist(void *c, const coffee_ota_record_t *r) { return step(c, 1, r); }
static bool check(void *c, coffee_ota_image_t i, const coffee_ota_record_t *r) {
    return step(c, 10 + i, r);
}
static bool write_slot(void *c, coffee_ota_image_t i, const coffee_ota_record_t *r) {
    return step(c, 20 + i, r);
}
static bool verify(void *c, coffee_ota_image_t i, const coffee_ota_record_t *r) {
    return step(c, 30 + i, r);
}
static bool select_slot(void *c) { return step(c, 40, NULL); }
static bool mark(void *c) { return step(c, 50, NULL); }

extern __typeof__(coffee_ota_record_seal) upstream_coffee_ota_record_seal;
extern __typeof__(coffee_ota_record_valid) upstream_coffee_ota_record_valid;
extern __typeof__(coffee_ota_record_select) upstream_coffee_ota_record_select;
extern __typeof__(coffee_ota_record_init) upstream_coffee_ota_record_init;
extern __typeof__(coffee_ota_record_set_backup) upstream_coffee_ota_record_set_backup;

// A future firmware reads these same 357 bytes after an interrupted write.
// Use independent seals before comparing recovery decisions.
static void journal_parity(const coffee_ota_ops_t *ops) {
    char id[65];
    memset(id, '7', 64);
    id[64] = 0;
    coffee_ota_record_t a, b;
    assert(upstream_coffee_ota_record_init(&a, id, id, id, 1000000, id));
    assert(coffee_ota_record_init(&b, id, id, id, 1000000, id));
    assert(memcmp(&a, &b, sizeof(a)) == 0);
    for (int fail = 2; fail >= 0; --fail) {
        Trace old = {.fail=fail}, now = {.fail=fail};
        coffee_ota_record_t x=a, y=b;
        x.generation=y.generation=UINT32_MAX;
        upstream_coffee_ota_record_seal(&x);
        coffee_ota_record_seal(&y);
        bool actual = coffee_ota_record_set_backup(&y, 5000, id, ops, &now);
        assert(actual == upstream_coffee_ota_record_set_backup(&x, 5000, id, ops, &old));
        assert(memcmp(&x, &y, sizeof(x)) == 0 && memcmp(&old, &now, sizeof(old)) == 0);
        if (!fail) a = x;
    }
    for (size_t byte=0; byte<sizeof(a); ++byte) {
        for (unsigned bit=0; bit<8; ++bit) {
            coffee_ota_record_t damaged=a;
            ((uint8_t *)&damaged)[byte] ^= 1U << bit;
            assert(!upstream_coffee_ota_record_valid(&damaged));
            assert(!coffee_ota_record_valid(&damaged));
        }
    }
    const uint32_t generations[] = {0, 1, 2, INT32_MAX, (1U<<31), UINT32_MAX-1, UINT32_MAX};
    for (unsigned i=0; i<sizeof(generations)/sizeof(*generations); ++i) {
        for (unsigned j=0; j<sizeof(generations)/sizeof(*generations); ++j) {
            a.generation = generations[i];
            b.generation = generations[j];
            upstream_coffee_ota_record_seal(&a);
            coffee_ota_record_seal(&b);
            unsigned origin = 2, chosen = 2;
            coffee_ota_record_t before={0}, after={0};
            bool valid = upstream_coffee_ota_record_select(&a, &b, &before, &origin);
            assert(coffee_ota_record_select(&a, &b, &after, &chosen) == valid);
            assert(origin==chosen && memcmp(&before,&after,sizeof(before))==0);
        }
    }
    printf("PASS OTA journal, %zu damaged bits, 49 generation pairs and 3 backup traces\n",
           sizeof(a)*8);
}

int main(void) {
    const coffee_ota_ops_t ops = {persist, check, write_slot, verify, select_slot, mark};
    journal_parity(&ops);
    unsigned trials = 0;
    for (unsigned phase = 1; phase <= COFFEE_OTA_PHASE_ROLLBACK_CONFIRMING; ++phase)
    for (int slot = 0; slot <= COFFEE_OTA_SLOT_ABORTED; ++slot)
    for (unsigned match = 0; match < 5; ++match)
    for (unsigned fail = 0; fail <= 8; ++fail)
    for (int confirm = 0; confirm < 2; ++confirm) {
        char running[65] = {0};
        memset(running, 'a', 64);
        coffee_ota_record_t a = {0};
        memset(a.transaction_id, 'b', 64);
        memset(a.candidate_release_id, match & 1 ? 'a' : 'c', 64);
        memset(a.previous_release_id, match & 2 ? 'a' : 'd', 64);
        memset(a.candidate_sha256, 'e', 64);
        if (phase != COFFEE_OTA_PHASE_STAGED) memset(a.backup_sha256, 'f', 64);
        a.candidate_bytes = 99999;
        a.backup_bytes = phase == COFFEE_OTA_PHASE_STAGED ? 0 : 99998;
        a.phase = phase;
        a.generation = fail % 2 ? 11 : UINT32_MAX;
        coffee_ota_record_t b = a;
        upstream_coffee_ota_record_seal(&a);
        coffee_ota_record_seal(&b);
        assert(memcmp(&a, &b, sizeof(a)) == 0);
        assert(coffee_ota_record_valid(&b));
        const char *release = match == 4 ? NULL : running;
        Trace old = {.fail = fail}, current = {.fail = fail};
        coffee_ota_error_t x = COFFEE_OTA_ERROR_CALLBACK, y = x;
        coffee_ota_result_t left = confirm ?
            upstream_coffee_ota_confirm_running_main(&a, release, &ops, &old, &x) :
            upstream_coffee_ota_recovery_step(&a, slot, release, &ops, &old, &x);
        coffee_ota_result_t right = confirm ?
            coffee_ota_confirm_running_main(&b, release, &ops, &current, &y) :
            coffee_ota_recovery_step(&b, slot, release, &ops, &current, &y);
        if (left != right || x != y || memcmp(&a, &b, sizeof(a)) ||
            memcmp(&old, &current, sizeof(old))) {
            fprintf(stderr, "OTA phase=%u slot=%d match=%u fail=%u confirm=%d\n",
                    phase, slot, match, fail, confirm);
            return 1;
        }
        ++trials;
    }
    printf("PASS %u OTA confirmation and recovery traces with interrupted writes\n", trials);
    return 0;
}
