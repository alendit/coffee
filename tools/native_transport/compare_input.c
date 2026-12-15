#include "brew_safety.h"
#include "steam_temperature_pid.h"
#include "upstream_input.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void check_signals(void) {
    const uint64_t now = 2000000;
    const uint64_t times[] = {0, now + 1, now, now - 499999, now - 500000, now - 500001};
    unsigned seen = 0, prime = 0, steam = 0;
    for (unsigned flags = 0; flags < 4096; ++flags) {
        coffee_brew_input_t s = {0};
        s.now_us = now;
        s.gicar_known = flags & 1;
        s.lcc_known = (flags >> 1) & 1;
        s.steam_mode_known = (flags >> 2) & 1;
        s.steam_mode = (flags >> 3) & 1;
        s.steam_button = (flags >> 4) & 1;
        s.hot_water_button = (flags >> 5) & 1;
        s.timer_state = (flags >> 6) & 7;
        s.timer_known = (flags >> 9) & 1;
        s.original_lcc_known = (flags >> 10) & 1;
        s.sensor_temperature_c = (flags >> 11) ? NAN : 92.5f;
        uint64_t *stamps[] = {&s.now_us, &s.last_gicar_rx_us, &s.last_lcc_rx_us,
            &s.pump_rx_us, &s.valve_rx_us, &s.sensor_rx_us, &s.brew_button_rx_us,
            &s.steam_button_rx_us, &s.hot_water_button_rx_us, &s.original_lcc_rx_us};
        for (unsigned j = 0; j < 10; ++j) *stamps[j] = now;
        for (unsigned j = 0; j < 10; ++j) {
            for (unsigned k = 0; k < 6; ++k) {
                *stamps[j] = times[k];
                coffee_brew_input_safety_t reason = coffee_brew_input_safety(&s);
                assert(reason == upstream_coffee_brew_input_safety(&s));
                assert(!strcmp(coffee_brew_input_safety_name(reason),
                               upstream_coffee_brew_input_safety_name(reason)));
                seen |= 1U << reason;
                bool allowed = coffee_brew_steam_input_safe(&s);
                assert(allowed == upstream_coffee_brew_steam_input_safe(&s));
                steam += allowed;
                assert(coffee_brew_steam_pump_exit_suppressed(&s, now) ==
                       upstream_coffee_brew_steam_pump_exit_suppressed(&s, now));
                bool start = coffee_brew_startup_prime_safe(&s, now, false, false, false, false);
                assert(start == upstream_coffee_brew_startup_prime_safe(
                    &s, now, false, false, false, false));
                prime += start;
                *stamps[j] = now;
            }
        }
    }
    assert(seen == 1023 && prime && steam);
    for (unsigned flags = 0; flags < 32; ++flags) {
        for (uint64_t t = 999998; t <= 1000002; ++t) {
            coffee_brew_input_t a = {0}, b = {0};
            a.brew_rise_rx_us = b.brew_rise_rx_us = 100;
            a.brew_gesture = b.brew_gesture = flags & 3;
            upstream_coffee_brew_gesture_observe(&a, flags & 4, flags & 8, flags & 16, t + 100);
            coffee_brew_gesture_observe(&b, flags & 4, flags & 8, flags & 16, t + 100);
            assert(a.brew_gesture == b.brew_gesture && a.brew_gesture_rx_us == b.brew_gesture_rx_us);
        }
    }
    puts("PASS 245,760 input checks, all 10 safety reasons and 160 button gestures");
}

int main(void) {
    check_signals();
    for (unsigned trial = 0; trial < 500; ++trial) {
        coffee_steam_pid_state_t a = {0}, b = {0};
        coffee_steam_pid_config_t gains = {
            trial % 2 ? 140.f : 93.f, trial % 8 * .08f, trial % 5 * .05f, trial % 31 * 3.f};
        float filter = trial % 2 ? 2.f : 18.4408f;
        uint64_t time = 0;
        for (unsigned i = 1; i <= 2000; ++i) {
            float x = -1, y = -1;
            time += i % 59 ? 200000 : 500001;
            uint64_t sample = i % 79 ? time : time - 200000;
            float temp = i % 107 ? gains.target_c + (int)(i % 61) * .1f - 3.f : NAN;
            int rc = upstream_coffee_steam_pid_step_filtered(&a, &gains, sample, temp, filter, &x);
            assert(rc == coffee_steam_pid_step_filtered(&b, &gains, sample, temp, filter, &y));
            assert(!memcmp(&x, &y, sizeof x) && !memcmp(&a, &b, sizeof a));
            if (rc < 0) {
                upstream_coffee_steam_pid_reset(&a);
                coffee_steam_pid_reset(&b);
            }
        }
    }
    puts("PASS 1,000,000 steam and preheat PID updates");
}
