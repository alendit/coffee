// Drive the complete FreeRTOS owner with the same synchronous peripherals
// for the reference and the candidate. Each trace stops at a task wait.
#include "driver/i2c_master.h"
#include "pump_strength_protocol.h"
#include "pump_strength_state.hpp"
#include "pump_flow_debug.h"
#include "brew_safety.h"
#include "pressure_sensor.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

#ifdef REFERENCE
#include "pump_strength_transport.hpp"
#include "pump_strength_transaction.hpp"
#else
#include "pump_port_idf.hpp"
#include "brew_pump_decision.hpp"
#include "brew_observations.hpp"
#include "shot_recipes.hpp"
#endif

constexpr uint8_t I2C = COFFEE_PUMP_INTERFACE_I2C;
constexpr uint8_t UART = COFFEE_PUMP_INTERFACE_UART;
[[maybe_unused]] constexpr unsigned configTICK_RATE_HZ = 1000;
using TickType_t = uint32_t;
constexpr TickType_t portMAX_DELAY = UINT32_MAX;
constexpr bool pdTRUE = true;
#define pdMS_TO_TICKS(n) (static_cast<uint32_t>(n))
static bool locked;
#define portENTER_CRITICAL(x) do { assert(!locked); locked = true; } while (0)
#define portEXIT_CRITICAL(x) do { assert(locked); locked = false; } while (0)

#ifdef REFERENCE
static coffee_pump_strength_state_t s_pump_strength;
#else
static PumpOwner s_pump;
static auto &s_pump_strength = s_pump.state;
#endif
static coffee_pump_link_status_t s_pump_link_status;
static coffee_pressure_status_t s_pressure_status;
#ifdef REFERENCE
static unsigned s_status;
#endif

enum Scenario { CALIBRATE, SHOT, IDLE, CHANGE, INTERRUPT, BUSY, RACE, CANCEL, RESET,
                WAKE, REPLACE, STALE, SWITCH_SHOT, DROP_ACK, CALIBRATION_LOST, STEAM };
enum Fault { OK, NO_REPLY, BAD_VERSION, STATUS_READ, BAD_STATUS, STATUS_ERROR, INVALID_ERROR,
             ERROR_READ, CALIBRATION_READ, BAD_CALIBRATION, BUSY_CALIBRATION, BAD_LEVEL,
             LEVEL_READ, FREQUENCY_READ, BAD_FREQUENCY, LOST_SET, FIRST_ZERO, POST_ZERO,
             NON_ZERO, LOST_SWITCH, MISSED_SWITCH, NO_COMMIT, NO_PREFERENCE, BAD_PREFERENCE,
             NO_CLAIM, NO_START, ADC_START, ADC_READ, NO_POWER, RESET_FAILED, THREE_RETRIES,
             TIMEOUT, FAULT_COUNT };

struct Run {
    Scenario scenario;
    Fault fault;
    uint8_t selected, mode, level;
    bool installed, primed, changed;
    uint32_t generation;
    uint64_t now, until;
    unsigned waits, starts, reads, switches, writes, zeroes, retries;
    unsigned reserves, receipts, sample_count, current_checks;
    uint8_t reply[40];
    unsigned count, cursor;
    unsigned noise, status_reads;
    uint64_t hash;
    void record(uint64_t op, uint64_t value = 0) {
        hash = ((hash ^ op) * 1099511628211ULL ^ value) * 1099511628211ULL;
    }
    void shot() {
        auto &s = s_pump_strength;
        if (!s.shot_active) {
            coffee_pump_strength_interface_preempt_for_shot(&s);
            assert(coffee_pump_strength_begin_shot(&s, "a", "recipe", 1, 72));
        }
    }
} run;

uint64_t now_us() { return run.now; }
uint64_t esp_timer_get_time() { return run.now; }
void vTaskDelay(TickType_t ticks) {
    assert(ticks > 0 && !locked);
    run.record(1, ticks);
    run.now += ticks * 1000ULL;
    if (run.scenario == REPLACE && !run.changed) {
        assert(coffee_pump_strength_override(&s_pump_strength, 27, "a", 0));
        run.changed = true;
    }
    if (run.scenario == INTERRUPT && s_pump_strength.interface_request_active)
        run.shot();
}

static coffee_brew_input_t sample() {
    assert(locked);
    coffee_brew_input_t v = {};
    v.gicar_known = v.lcc_known = v.original_lcc_known = v.steam_mode_known = 1;
    v.steam_mode = run.scenario == STEAM;
    v.last_gicar_rx_us = v.last_lcc_rx_us = v.original_lcc_rx_us = run.now;
    v.brew_button_rx_us = v.steam_button_rx_us = v.hot_water_button_rx_us = run.now;
    if (run.scenario == STALE && (run.primed || run.waits)) v.last_lcc_rx_us = 0;
    return v;
}

#ifdef REFERENCE
struct BrewObservationPumpGate { coffee_brew_input_t input; bool shot_active; };
struct Observations {
    bool shot_idle_locked(unsigned) const { assert(locked); return !s_pump_strength.shot_active; }
    BrewObservationPumpGate pump_gate_locked(unsigned) const { return {sample(), false}; }
} s_brew_observations;
#else
extern "C" void coffee_brew_enter(coffee_brew_access_t *access) {
    static ShotRecipes recipes;
    static BrewObservationOwner observations;
    static coffee_shot_live_summary_t live;
    portENTER_CRITICAL(nullptr);
    observations.publish_telemetry_input_locked(sample(), 0);
    live.phase = s_pump_strength.shot_active ? COFFEE_SHOT_LIVE_MACHINE : COFFEE_SHOT_LIVE_IDLE;
    *access = {&s_pump, &recipes, &live, &observations};
}

extern "C" void coffee_brew_leave() { portEXIT_CRITICAL(nullptr); }
#endif

bool coffee_uart_startup_prime_claim(uint32_t setup, uint32_t *generation) {
    assert(!locked && setup == 1000000 && !run.primed);
    run.record(2);
    if (run.fault == NO_CLAIM || run.scenario == BUSY || run.generation >= 2) return false;
    *generation = ++run.generation;
    run.primed = true;
    run.until = run.now + setup;
    return true;
}
bool coffee_uart_startup_prime_current(uint32_t generation) {
    assert(!locked && generation == run.generation);
    ++run.current_checks;
    if (run.scenario == SWITCH_SHOT && s_pump_strength.interface_switch_issued)
        run.shot();
    return run.primed && run.now < run.until;
}
bool coffee_uart_startup_prime_start(uint32_t generation, uint32_t on_us) {
    assert(!locked && generation == run.generation && on_us == 3000000);
    run.record(3);
    if (run.fault == NO_START) return false;
    run.until = run.now + on_us;
    if (run.scenario == CALIBRATION_LOST) run.until = run.now + 250000;
    return true;
}
bool coffee_uart_startup_prime_release(uint32_t generation, bool clear) {
    assert(!locked && generation == run.generation && clear && run.primed);
    run.primed = false;
    run.record(4);
    return true;
}
bool coffee_data_plane_pressure_event(const coffee_pressure_event_t *event) {
    assert(!locked);
    run.record(5, event->kind);
    run.record(event->reason, event->sequence);
    run.record(event->generation, event->i2c_operation);
    ++run.sample_count;
    return true;
}
bool flow_debug_capture_command_reserve(const char *shot) {
    assert(!locked && !strcmp(shot, "a"));
    ++run.reserves;
    return true;
}
void flow_debug_capture_command_cancel(const char *) { assert(!locked); --run.reserves; }
void flow_debug_capture_command(const coffee_pump_flow_debug_command_t *r, const char *shot) {
    assert(!locked && !strcmp(shot, "a") && ++run.receipts <= run.reserves);
    run.record(r->desired_generation, r->sent_us);
    run.record(r->acknowledged_us, r->finished_us);
    run.record(r->retry_deadline_us, r->percent);
    run.record(r->result, r->interface_mode);
}

struct M5Test {
    struct Internal {
        bool readRegister(int address, int reg, uint8_t *bytes, size_t count, unsigned hz) {
            assert(!locked && hz == 100000 && (address == 0x58 || address == 0x34));
            run.record(6, reg);
            memset(bytes, 0xff, count);
            return run.fault != NO_POWER;
        }
    } In_I2C;
} M5;
using nvs_handle_t = unsigned;
enum { NVS_READONLY, NVS_READWRITE, ESP_ERR_NVS_NOT_FOUND };
int nvs_open(const char *ns, int access, nvs_handle_t *handle) {
    assert(!locked && !strcmp(ns, "coffee"));
    *handle = access + 1;
    return ESP_OK;
}
int nvs_get_u8(nvs_handle_t h, const char *name, uint8_t *value) {
    assert(h == 1 && !strcmp(name, "pump_if"));
    if (run.fault == NO_PREFERENCE) return ESP_ERR_NVS_NOT_FOUND;
    *value = run.fault == BAD_PREFERENCE ? 0x80 : run.selected;
    return ESP_OK;
}
int nvs_set_u8(nvs_handle_t h, const char *name, uint8_t value) {
    assert(h == 2 && !strcmp(name, "pump_if"));
    run.record(7, value);
    return ESP_OK;
}
int nvs_commit(nvs_handle_t) { return run.fault == NO_COMMIT ? -1 : ESP_OK; }
void nvs_close(nvs_handle_t) {}

bool set_level(uint8_t level) {
    ++run.writes;
    if (!level) ++run.zeroes;
    if (run.scenario == RACE && !run.changed) {
        run.changed = true;
        assert(coffee_pump_strength_override(&s_pump_strength, 27, "a", 0));
    }
    run.level = level;
    if (run.fault == LOST_SET || (run.fault == FIRST_ZERO && run.zeroes == 1) ||
        (run.fault == POST_ZERO && run.zeroes > 1) ||
        (run.fault == THREE_RETRIES && run.writes <= 3)) {
        ++run.retries;
        return false;
    }
    return true;
}
bool change_mode() {
    assert(!locked && run.primed && s_pump_strength.interface_switch_issued);
    assert(!s_pump_strength.shot_active && run.level == 0 && ++run.switches == 1);
    if (run.fault == MISSED_SWITCH) return false;
    run.mode = run.mode == UART ? I2C : UART;
    return run.fault != LOST_SWITCH && run.scenario != DROP_ACK;
}

esp_err_t i2c_master_transmit_receive(FakeI2cDevice *device, const uint8_t *w, size_t wn,
        uint8_t *v, size_t n, int timeout) {
    assert(!locked && device == &expected_device && device->live && !run.installed);
    assert(wn == 1 && n == 1 && timeout == 200);
    run.now += 1000;
    run.record(8, w[0]);
    if (run.mode != I2C || run.fault == NO_REPLY) return -17;
    switch (w[0]) {
    case 0:
        if (++run.status_reads % 2) { *v = 0xfe; break; }
        if (run.fault == STATUS_READ) return -1;
        *v = run.fault == BAD_STATUS ? 0xf1 : run.fault == STATUS_ERROR ? 3 : 1;
        break;
    case 2:
        if (run.fault == ERROR_READ) return -1;
        *v = run.fault == INVALID_ERROR ? 1 : 0;
        break;
    case 3: *v = run.fault == BAD_VERSION ? 0xff : 1; break;
    case 0x10:
        if (run.fault == LEVEL_READ) return -1;
        *v = run.fault == BAD_LEVEL ? 101 : run.fault == NON_ZERO ? 10 : run.level;
        break;
    case 0x20:
        if (run.fault == FREQUENCY_READ) return -1;
        *v = run.fault == BAD_FREQUENCY ? 42 : 50;
        break;
    case 0x23:
        if (run.fault == CALIBRATION_READ) return -1;
        *v = run.fault == BAD_CALIBRATION ? 2 : run.fault == BUSY_CALIBRATION ? 0 : 1;
        break;
    default: assert(false);
    }
    return ESP_OK;
}
esp_err_t i2c_master_probe(FakeI2cBus *bus, uint16_t address, int timeout) {
    assert(bus == &expected_bus && bus->live && address == 0x50 && timeout == 200);
    run.record(9);
    return 0x105;
}
esp_err_t i2c_master_transmit(FakeI2cDevice *device, const uint8_t *w, size_t wn, int timeout) {
    assert(!locked && device->live && !run.installed);
    if (device == &adc_device) {
        assert(wn == 1 && w[0] == 0x9c && timeout == 10);
        run.record(10);
        ++run.starts;
        return run.fault == ADC_START ? -2 : ESP_OK;
    }
    assert(device == &expected_device && wn == 2 && timeout == 200);
    run.now += 1000;
    run.record(11, (w[0] << 8) | w[1]);
    if (run.mode != I2C || run.fault == NO_REPLY) return -17;
    if (w[0] == 0x10) return set_level(w[1]) ? ESP_OK : -1;
    assert(w[0] == 1 && (w[1] == 2 || w[1] == 3));
    if (w[1] == 3) return change_mode() ? ESP_OK : ESP_ERR_TIMEOUT;
    return run.fault == RESET_FAILED ? -1 : ESP_OK;
}
esp_err_t i2c_master_receive(FakeI2cDevice *device, uint8_t *v, size_t n, int timeout) {
    assert(!locked && device == &adc_device && device->live && n == 3 && timeout == 10);
    run.record(12);
    ++run.reads;
    v[0] = 8; v[1] = 24; v[2] = 0x1c;
    return run.fault == ADC_READ ? ESP_ERR_TIMEOUT : ESP_OK;
}

enum { UART_NUM_2 = 2, UART_DATA_8_BITS, UART_PARITY_DISABLE, UART_STOP_BITS_1,
       UART_HW_FLOWCTRL_DISABLE, UART_SCLK_DEFAULT, GPIO_MODE_INPUT, GPIO_MODE_OUTPUT,
       UART_PIN_NO_CHANGE = -1 };
struct uart_config_t {
    int baud_rate, data_bits, parity, stop_bits, flow_ctrl, rx_flow_ctrl_thresh, source_clk;
};
#define UART_HW_FIFO_LEN(x) 128
int uart_param_config(int id, const uart_config_t *c) {
    assert(!locked && !expected_bus.live && !run.installed && id == 2 && c->baud_rate == 115200 &&
        c->data_bits == UART_DATA_8_BITS && c->parity == UART_PARITY_DISABLE &&
        c->stop_bits == UART_STOP_BITS_1 && c->flow_ctrl == UART_HW_FLOWCTRL_DISABLE);
    return ESP_OK;
}
int uart_driver_install(int, int size, int, int, void *, int) {
    assert(size == 256 && !run.installed);
    run.installed = true;
    return ESP_OK;
}
int gpio_set_direction(int pin, int dir) {
    assert((pin == 1 && dir == GPIO_MODE_OUTPUT) || (pin == 2 && dir == GPIO_MODE_INPUT));
    return ESP_OK;
}
int uart_set_pin(int id, int tx, int rx, int, int) {
    assert(id == 2 && tx == 1 && rx == 2);
    return ESP_OK;
}
int uart_driver_delete(int) { assert(run.installed); run.installed = false; return ESP_OK; }
int uart_flush_input(int) { assert(run.installed); run.count = run.cursor = 0; return ESP_OK; }
int uart_wait_tx_done(int, TickType_t timeout) { assert(timeout == 20); return ESP_OK; }
int uart_write_bytes(int id, const void *buf, size_t len) {
    auto *w = static_cast<const uint8_t *>(buf);
    assert(!locked && id == 2 && run.installed && !expected_bus.live && w[0] == 2);
    run.record(13, (w[1] << 8) | (len == 4 ? w[3] : 0));
    run.now += 1000;
    if (run.mode != UART || run.fault == NO_REPLY) return len;
    if (w[1] == 'X') return run.fault == RESET_FAILED ? -1 : static_cast<int>(len);
    if (w[1] == 'S') {
        assert(len == 4 && w[2] == 0);
        if (!set_level(w[3])) return len;
    } else if (w[1] == 0x5b) {
        if (!change_mode()) return len;
    } else if (w[1] == 'G') {
        assert(len == 3 && w[2] == 0);
        if (run.fault == LEVEL_READ) return len;
    } else {
        assert(w[1] == 'R' && len == 2);
        if (run.fault == FREQUENCY_READ) return len;
    }
    for (unsigned i = 0; i < run.noise; ++i) run.reply[run.count++] = 0xbb;
    run.reply[run.count++] = 0;
    if (w[1] == 'R') run.reply[run.count++] = run.fault == BAD_FREQUENCY ? 42 : 50;
    if (w[1] == 'G') run.reply[run.count++] =
        run.fault == BAD_LEVEL ? 101 : run.fault == NON_ZERO ? 10 : run.level;
    return len;
}
int uart_read_bytes(int, void *b, size_t n, TickType_t ticks) {
    assert(!locked && run.installed && n == 1 && ticks <= 200);
    if (run.cursor >= run.count || run.fault == TIMEOUT) {
        run.now += ticks * 1000ULL;
        return 0;
    }
    *static_cast<uint8_t *>(b) = run.reply[run.cursor++];
    return 1;
}

constexpr unsigned waits_per_run = 6;
void ulTaskNotifyTake(bool, TickType_t timeout) {
    assert(!locked && !run.primed && run.receipts == run.reserves);
    const auto &s = s_pump_strength;
    const auto &l = s_pump_link_status;
    const auto &p = s_pressure_status;
    std::printf("%d %d %u %u %u %u %llu %016llx | %u %u %u %u %u %u %u %u %u %u %u %u [%s] [%s] | "
                "%u %u %u %u %u %u %u %u %u %u %u %d %u %d %u %u %u %u %u %u %u %u %u %u [%s] | "
                "%u %u %u %u %u %u %u %u %u %u\n",
        run.scenario, run.fault, run.selected, run.mode, run.waits, timeout,
        (unsigned long long)run.now, (unsigned long long)run.hash,
        s.worker_available, s.readiness, s.shot_active, s.desired_percent, s.acknowledged_valid,
        s.acknowledged_percent, s.set_ack_uncertain, s.recovery_pending, s.startup_calibration_state,
        s.startup_calibration_valid, s.startup_calibration_frequency_hz,
        s.startup_calibration_get_percent, s.error, s.startup_calibration_error,
        l.selected_interface_mode, l.interface_selection_persisted, l.interface_mode,
        l.interface_connected, l.interface_migration_ack_uncertain, l.dimmer_version_valid,
        l.dimmer_status_valid, l.dimmer_error_valid, l.dimmer_level_valid, l.dimmer_level_percent,
        l.i2c_version_transfer_result_valid, l.i2c_version_transfer_result,
        l.i2c_address_probe_result_valid, l.i2c_address_probe_result,
        l.i2c_status_discarded_valid, l.i2c_status_discarded, l.i2c_status_authoritative_valid,
        l.i2c_status_authoritative, l.i2c_status_rejected_valid, l.i2c_status_rejected,
        l.dimmer_calibration_ready, l.power_diag_valid_mask, l.power_diag_error_mask, l.power_ts_raw,
        l.interface_error, run.switches, run.writes, run.current_checks, run.receipts, run.starts,
        run.reads, run.sample_count, p.state, p.sequence, p.generation);
    if (++run.waits == waits_per_run) {
#ifdef REFERENCE
        throw true;
#else
        return;
#endif
    }
    run.now += (run.scenario == WAKE ? std::min(timeout, 2U) : std::min(timeout, 10000U)) * 1000ULL;
}

#include "data_plane_pump_owner.inc.hpp"

#ifndef REFERENCE
static int32_t test_exchange(uint8_t op, coffee_pump_turn_t *turn) {
    switch (op) {
    case COFFEE_DIMMER_RESERVE: return flow_debug_capture_command_reserve(turn->shot_id);
    case COFFEE_DIMMER_DEBUG: flow_debug_capture_command(&turn->receipt, turn->shot_id); return 0;
    case COFFEE_DIMMER_CANCEL: flow_debug_capture_command_cancel(turn->shot_id); return 0;
    default: break;
    }
    return pump_exchange(op, turn);
}
#endif

static void exercise(Scenario scenario, Fault fault, uint8_t selected, uint8_t mode, unsigned noise) {
    run = {};
    run.scenario = scenario;
    run.fault = fault;
    run.mode = mode;
    run.selected = selected;
    run.noise = noise;
    run.now = 1000000;
    run.level = 55;
    s_pump_link_status = {};
    s_pressure_status = {};
    auto &s = s_pump_strength;
    coffee_pump_strength_init(&s);
    coffee_pump_strength_worker_available(&s, true, nullptr);
    assert(coffee_pump_strength_select_recipe(&s, "recipe", 1, 72));
    switch (scenario) {
    case RACE: case SHOT: case REPLACE: run.shot(); break;
    case CHANGE: case INTERRUPT: case CANCEL: case SWITCH_SHOT: case DROP_ACK:
        assert(coffee_pump_strength_interface_request(&s, selected == I2C ? UART : I2C, s.idle_generation));
        if (scenario == CANCEL) run.shot();
        break;
    case IDLE: case RESET:
        coffee_pump_strength_startup_calibration_update(&s, COFFEE_PUMP_STARTUP_CALIBRATION_READY,
            true, 50, true, 0, nullptr);
        assert(coffee_pump_strength_record_set_ack(&s, 100));
        assert(coffee_pump_strength_override(&s, 47, nullptr, s.idle_generation));
        if (scenario == RESET) assert(coffee_pump_strength_reset(&s, nullptr, s.idle_generation));
        break;
    default: break;
    }
#ifdef REFERENCE
    try { pump_strength_task(nullptr); } catch (bool) {}
    expected_bus = {};
    expected_device = {};
    adc_device = {};
#else
    auto driver = s_port_driver;
    driver.exchange = [](uint8_t op, coffee_pump_turn_t *turn) -> int32_t {
        auto result = test_exchange(op, turn);
        return (op == COFFEE_DIMMER_WAIT && run.waits == waits_per_run) ? -1 : result;
    };
    coffee_pump_task(&driver);
    assert(!run.installed && !expected_bus.live && !expected_device.live && !adc_device.live);
#endif
    assert(!locked && run.waits == waits_per_run);
    if (scenario == SHOT && fault == THREE_RETRIES && mode == selected)
        assert(run.retries == 3 && run.writes == 4 && !s.set_ack_uncertain &&
            s.acknowledged_percent == 72 && run.receipts == 4);
    if (fault == OK && mode == selected && noise < 32) {
        if (mode == I2C && scenario == SHOT)
            assert(s_pump_link_status.i2c_status_discarded_valid &&
                s_pump_link_status.i2c_status_discarded == 0xfe &&
                s_pump_link_status.i2c_status_authoritative_valid &&
                s_pump_link_status.i2c_status_authoritative == 1);
        if (scenario == CALIBRATE) {
            assert(s.startup_calibration_valid && s.acknowledged_percent == 100);
            if (mode == I2C) assert(run.zeroes == 2 && run.reads);
        }
        if (scenario == CHANGE || scenario == DROP_ACK) assert(run.switches == 1 && run.mode != mode);
        if (scenario == SWITCH_SHOT || scenario == INTERRUPT || scenario == CANCEL)
            assert(run.switches == 0);
        if (scenario == RACE || scenario == REPLACE)
            assert(s.acknowledged_percent == 27 && run.receipts == (scenario == RACE ? 2 : 1));
    }
}

#ifndef REFERENCE
// Hold a failed release across several back-to-back probes. IDF doubles
// reject duplicate destruction and attempts to reuse a live bus or client.
static bool *blocked;
static void test_lifetime(bool *failure, bool reopen) {
    run = {};
    run.scenario = BUSY;
    run.fault = reopen ? MISSED_SWITCH : OK;
    run.mode = run.selected = I2C;
    run.now = 1000000;
    blocked = failure;
    auto &s = s_pump_strength;
    coffee_pump_strength_init(&s);
    coffee_pump_strength_worker_available(&s, true, nullptr);
    auto driver = s_port_driver;
    driver.exchange = [](uint8_t op, coffee_pump_turn_t *turn) -> int32_t {
        auto result = test_exchange(op, turn);
        if (op != COFFEE_DIMMER_WAIT) return result;
        if (run.waits == 1) {
            assert(run.starts == 1 && !run.reads && adc_device.live);
            run.scenario = CHANGE;
            if (blocked) *blocked = true;
            assert(coffee_pump_strength_interface_request(&s_pump_strength, UART,
                s_pump_strength.idle_generation));
        } else if (run.waits == 2) {
            assert(!run.reads && run.switches == 1);
            if (blocked) {
                assert(!run.installed && run.starts == 1 && !s_pressure_status.bus_available);
                *blocked = false;
            } else {
                // Both transports changed between pressure steps and the
                // ADC address was reused. The old conversion must be dead.
                assert(run.starts == 2 && s_pressure_status.generation == 2);
            }
        }
        return run.waits == waits_per_run ? -1 : result;
    };
    coffee_pump_task(&driver);
    assert(run.waits == waits_per_run && !run.installed && !expected_bus.live);
    if (failure) assert(s_pump_link_status.interface_mode == UART);
}

int main(int argc, char **) {
    if (argc > 1) {
        for (auto *failure : {&adc_device.fail_remove, &expected_device.fail_remove,
                &fail_delete, &fail_reset}) test_lifetime(failure, false);
        test_lifetime(nullptr, true);
        for (auto *failure : {&fail_create, &expected_device.fail_attach, &adc_device.fail_attach}) {
            *failure = true;
            exercise(SHOT, ADC_START, I2C, I2C, 0);
            *failure = false;
            if (failure == &adc_device.fail_attach)
                assert(s_pressure_status.consecutive_errors && s_pump_strength.acknowledged_percent == 72);
            else assert(!run.starts && !run.reads);
        }
        return 0;
    }
#else
int main() {
#endif
    for (unsigned scenario = CALIBRATE; scenario <= STEAM; ++scenario)
        for (int fault = OK; fault < FAULT_COUNT; ++fault)
            for (auto selected : {UART, I2C})
                for (auto mode : {UART, I2C})
                    exercise(Scenario(scenario), Fault(fault), selected, mode, 0);
    for (unsigned noise = 1; noise <= 33; ++noise) exercise(SHOT, OK, UART, UART, noise);
}
