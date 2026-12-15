#include <cassert>
#include <cstdio>
#include <cstring>
#include "original_clock.h"

extern "C" int coffee_berlin_minute(int64_t);
extern "C" void coffee_display_utc(int64_t, char *);

static unsigned count;
static void check(time_t t) {
    struct tm utc = {};
    assert(gmtime_r(&t, &utc));
    char expected[24] = {}, actual[24] = {};
    assert(strftime(expected, sizeof(expected), "%d.%m.%Y %H:%M UTC", &utc) == 20);
    coffee_display_utc(t, actual);
    assert(!strcmp(expected, actual));
    assert(coffee_berlin_minute(t) == coffee_display_timing::berlin_minute(t));
    ++count;
}

int main() {
    // All days of a Gregorian cycle. Test both sides of the 01:00 UTC
    // offset change, including the non-leap centuries.
    for (time_t t = 946684800; t < 13569465600LL; t += 86400) {
        check(t + 3599);
        check(t + 3600);
        check(t + 86399);
    }
    check(-1);
    check(0);
    check(253402300799LL);
    std::printf("PASS display UTC and scheduled sleep: %u timestamps\n", count);
}
