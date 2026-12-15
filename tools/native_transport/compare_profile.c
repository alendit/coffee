// Compare the entire cold-boot admission boundary with the pinned cJSON
// parser and original native validator. No I/O or SHA is needed here.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "machine_profile.h"
#include "cJSON.h"
#include "upstream_profile.h"

static unsigned count, accepted;

static void compare(char *bytes, size_t size) {
    coffee_uart_config_t original[2], current[2];
    bool was = original_decode(bytes, size, original);
    bool now = coffee_machine_profile_decode((const uint8_t *)bytes, size, current);
    if (was != now) {
        fprintf(stderr, "profile admission differs at case %u, length %zu\n", count, size);
        assert(was == now);
    }
    ++count;
    if (!was) return;
    ++accepted;
    for (unsigned i = 0; i < 2; ++i) {
        const coffee_uart_config_t *a = &original[i], *b = &current[i];
        assert(a->id == b->id && a->rx == b->rx && a->tx == b->tx);
        assert(a->baudrate == b->baudrate && a->bits == b->bits);
        assert(a->parity == b->parity && a->stop == b->stop);
        assert(a->invert_tx == b->invert_tx && a->invert_rx == b->invert_rx);
    }
}

int main(void) {
    char bytes[4098];
    unsigned size;
    while (scanf("%u:", &size) == 1) {
        assert(size <= 4097 && fread(bytes, 1, size, stdin) == size);
        bool first = count == 0;
        compare(bytes, size);
        if (!first) continue;
        assert(accepted == 1);
        for (size_t i = 0; i < size; ++i) {
            // XOR by each non-zero byte covers every possible replacement.
            for (unsigned mask = 1; mask < 256; ++mask) {
                bytes[i] ^= mask;
                compare(bytes, size);
                bytes[i] ^= mask;
            }
        }
        // original_decode writes a terminator. Test the prefixes backwards.
        while (size) compare(bytes, --size);
    }
    assert(feof(stdin) && accepted > 1 && count > accepted);
    printf("PASS %u boot profiles including all byte substitutions and truncations (%u accepted)\n",
           count, accepted);
    return 0;
}
