#include "pump_strength_state.hpp"
#include "pump_strength_protocol.h"
#include "pump_strength_transaction.hpp"
#include "cores3_port_power_safety.hpp"
#include "pump_strength_interface.hpp"
#include "pump_strength_transport.hpp"
#include "brew_safety.h"

#include <stdio.h>
#include <string.h>

#define CHECK(value) do { \
    if (!(value)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #value); \
        return 1; \
    } \
} while (0)

struct FakeUart {
    coffee_pump_strength_state_t *state = nullptr;
    coffee_pump_link_status_t *link = nullptr;
    uint8_t frequency = 49;
    uint8_t level = 100;
    uint8_t boot_level = 100;
    uint8_t last_set_value = 0;
    uint8_t last_acknowledged_value = 0;
    uint8_t events[128] = {};
    size_t event_count = 0;
    uint64_t fake_time_us = 0;
    uint64_t last_command_us = 0;
    uint64_t next_flow_sample_us = 0;
    uint64_t set_ack_delay_us = 0;
    uint32_t flow_sequence = 0;
    bool has_command = false;
    uint64_t command_times_us[128] = {};
    size_t command_count = 0;
    unsigned command_gap_waits = 0;
    unsigned uart_starts = 0;
    unsigned boot_gets = 0;
    unsigned uart_stops = 0;
    unsigned i2c_calls = 0;
    unsigned migration_calls = 0;
    unsigned frequency_reads = 0;
    unsigned level_reads = 0;
    unsigned set_writes = 0;
    unsigned set_acks = 0;
    bool uart_begin_ok = true;
    bool boot_get_ack = true;
    bool frequency_ack = true;
    bool get_ack = true;
    bool set_ack = true;
    bool current = true;
    bool stale_after_gap = false;
    bool begin_shot_after_set = false;
    bool set_acknowledged = false;
    bool flow_during_ack_once = false;
    const coffee_pump_flow_model_t *flow_model = nullptr;

    void record(uint8_t event) { events[event_count++] = event; }
    void record_command(uint8_t event) {
        record(event);
        if (command_count < sizeof(command_times_us) /
                            sizeof(command_times_us[0]))
            command_times_us[command_count++] = fake_time_us;
        last_command_us = fake_time_us;
        has_command = true;
    }
    void advance_flow_until(uint64_t until_us) {
        while (state != nullptr && next_flow_sample_us != 0 &&
               next_flow_sample_us <= until_us) {
            coffee_pump_strength_flow_observe(state, true, 1000000U,
                1, 1, 1, true, true, 1, ++flow_sequence,
                next_flow_sample_us, 400, next_flow_sample_us, 1,
                true, 0, flow_model);
            next_flow_sample_us += 100000U;
        }
        fake_time_us = until_us;
    }
    bool wait_command_gap() {
        ++command_gap_waits;
        if (has_command && fake_time_us - last_command_us < 100000U) {
            const uint64_t ready_us = last_command_us + 100000U;
            if (flow_during_ack_once)
                advance_flow_until(ready_us);
            else
                fake_time_us = ready_us;
        }
        if (stale_after_gap) {
            stale_after_gap = false;
            current = false;
        }
        return true;
    }
    bool latest_target(uint8_t *percent) {
        if (state == nullptr || percent == nullptr ||
            !current) return false;
        bool active = false;
        char latest_shot_id[COFFEE_SHOT_ID_BYTES] = {};
        return coffee_pump_strength_target_snapshot(state, percent,
            &active, latest_shot_id);
    }
    bool command_gaps_valid() const {
        for (size_t i = 1; i < command_count; ++i) {
            if (command_times_us[i] - command_times_us[i - 1] < 100000U)
                return false;
        }
        return true;
    }
    bool begin_uart() {
        ++uart_starts;
        return uart_begin_ok;
    }
    bool uart_read_level(uint8_t *value) {
        ++boot_gets;
        if (!boot_get_ack || value == nullptr) return false;
        *value = boot_level;
        return true;
    }
    bool end_uart() { ++uart_stops; return true; }
    bool begin_i2c() { ++i2c_calls; return false; }
    bool read_i2c_register(uint8_t, uint8_t *) {
        ++i2c_calls;
        return false;
    }
    bool uart_switch_to_i2c() { ++migration_calls; return false; }
    bool read_frequency(uint8_t *value) {
        ++frequency_reads;
        record_command('F');
        if (!frequency_ack) {
            fake_time_us += 200000U;
            coffee_pump_link_uart_failure(link, false, "frequency_no_ack");
            return false;
        }
        *value = frequency;
        coffee_pump_link_uart_connected(link);
        return true;
    }
    bool read_level(uint8_t *value) {
        ++level_reads;
        record_command('G');
        if (!get_ack) {
            fake_time_us += 200000U;
            coffee_pump_link_uart_failure(link, false,
                set_acknowledged ? "verify_no_ack" : "get_no_ack");
            return false;
        }
        *value = level;
        return true;
    }
    bool set_level(uint32_t value) {
        ++set_writes;
        record_command('S');
        last_set_value = static_cast<uint8_t>(value);
        if (!set_ack) {
            coffee_pump_link_uart_failure(link, false, "set_no_ack");
            fake_time_us += 200000U;
            return false;
        }
        set_acknowledged = true;
        record('A');
        ++set_acks;
        (void)value;
        if (begin_shot_after_set && state != nullptr) {
            begin_shot_after_set = false;
            (void)coffee_pump_strength_begin_shot(state, "idle-race-shot",
                state->selected_recipe_id, state->selected_recipe_revision,
                state->selected_percent);
        }
        coffee_pump_link_uart_connected(link);
        if (set_ack_delay_us != 0) {
            const uint64_t ack_at_us = fake_time_us + set_ack_delay_us;
            if (flow_during_ack_once) {
                flow_during_ack_once = false;
                advance_flow_until(ack_at_us);
            } else {
                fake_time_us = ack_at_us;
            }
        }
        return true;
    }
    bool record_set_ack(uint32_t percent) {
        const bool recorded = state != nullptr &&
            coffee_pump_strength_record_set_ack(state, percent);
        if (recorded) last_acknowledged_value = static_cast<uint8_t>(percent);
        return recorded;
    }
};

struct FakeDimmerLink {
    uint8_t registers[256] = {};
    uint8_t actual_mode = COFFEE_PUMP_INTERFACE_UART;
    uint8_t configured_mode = COFFEE_PUMP_INTERFACE_UART;
    uint8_t uart_level = 40;
    uint8_t stored_mode = COFFEE_PUMP_INTERFACE_UART;
    uint8_t last_written_register = 0;
    uint8_t last_written_value = 0;
    bool readback_level_override_valid = false;
    uint8_t readback_level_override = 0;
    bool stored = false;
    bool persist_ok = true;
    bool uart_available = true;
    bool i2c_available = true;
    bool uart_read_ack = true;
    bool i2c_read_ack = true;
    int32_t version_transfer_result = 0;
    int32_t version_failure_result = 0x107;
    int32_t address_probe_result = 0x105;
    bool i2c_write_ack = true;
    bool uart_switch_ack = true;
    bool i2c_switch_ack = true;
    unsigned switch_calls = 0;
    unsigned i2c_writes = 0;
    unsigned uart_writes = 0;
    unsigned version_transfer_calls = 0;
    unsigned address_probe_calls = 0;
    char events[128] = {};
    size_t event_count = 0;
    coffee_pump_link_status_t *link = nullptr;
    coffee_pump_strength_state_t *owner_state = nullptr;
    bool interface_current = true;
    bool prime_fence_current = true;
    bool switch_issued = false;
    bool mode_switch_sent = false;
    bool mode_switch_attempt_active = false;
    bool preempt_during_zero = false;
    bool preempt_during_second_gap = false;
    bool preempt_before_switch_command = false;
    bool preempt_during_switch = false;
    unsigned gap_count = 0;

    void event(char value) {
        if (event_count < sizeof(events)) events[event_count++] = value;
    }
    bool begin_uart() {
        event('u');
        if (!uart_available) return false;
        configured_mode = COFFEE_PUMP_INTERFACE_UART;
        return true;
    }
    bool begin_i2c() {
        event('i');
        if (!i2c_available) return false;
        configured_mode = COFFEE_PUMP_INTERFACE_I2C;
        return true;
    }
    void shot_start() {
        prime_fence_current = false;
        if (owner_state != nullptr) {
            coffee_pump_strength_interface_preempt_for_shot(owner_state);
            owner_state->shot_active = 1;
        } else {
            interface_current = false;
        }
    }
    bool interface_change_current() {
        return prime_fence_current && (owner_state == nullptr ?
            interface_current :
            coffee_pump_strength_interface_current(owner_state));
    }
    bool begin_interface_switch() {
        if (!interface_change_current()) return false;
        if (owner_state == nullptr) switch_issued = true;
        else switch_issued = coffee_pump_strength_interface_begin_switch(
            owner_state);
        return switch_issued;
    }
    bool interface_switch_committed() const {
        const bool owner_committed = owner_state == nullptr ? switch_issued :
            owner_state->interface_request_active &&
            owner_state->interface_switch_issued &&
            !owner_state->interface_request_cancelled &&
            !owner_state->shot_active;
        return prime_fence_current && owner_committed;
    }
    bool wait_command_gap() {
        event('w');
        ++gap_count;
        if (preempt_during_second_gap && gap_count == 2U) shot_start();
        return true;
    }
    bool uart_read_level(uint8_t *level) {
        event('g');
        if (level == nullptr || configured_mode != COFFEE_PUMP_INTERFACE_UART ||
            actual_mode != COFFEE_PUMP_INTERFACE_UART || !uart_read_ack)
            return false;
        *level = uart_level;
        return true;
    }
    bool i2c_read_register(uint8_t reg, uint8_t *value) {
        event('r');
        if (value == nullptr || configured_mode != COFFEE_PUMP_INTERFACE_I2C ||
            actual_mode != COFFEE_PUMP_INTERFACE_I2C || !i2c_read_ack)
            return false;
        *value = reg == COFFEE_PUMP_I2C_REGISTER_LEVEL &&
            readback_level_override_valid ? readback_level_override :
                                           registers[reg];
        return true;
    }
    int32_t i2c_read_register_result(uint8_t reg, uint8_t *value) {
        event('r');
        ++version_transfer_calls;
        if (value == nullptr || reg != COFFEE_PUMP_I2C_REGISTER_VERSION)
            return 0x102;
        if (configured_mode != COFFEE_PUMP_INTERFACE_I2C ||
            actual_mode != COFFEE_PUMP_INTERFACE_I2C)
            return 0x103;
        if (!i2c_read_ack) return version_failure_result;
        if (version_transfer_result != 0) return version_transfer_result;
        *value = registers[reg];
        return 0;
    }
    int32_t i2c_probe_address_result(uint16_t address) {
        ++address_probe_calls;
        return address == COFFEE_PUMP_I2C_ADDRESS ? address_probe_result :
            0x102;
    }
    bool i2c_write_register(uint8_t reg, uint8_t value) {
        if (mode_switch_attempt_active) {
            if (!interface_switch_committed()) return false;
            mode_switch_sent = true;
        }
        event('x');
        ++i2c_writes;
        last_written_register = reg;
        last_written_value = value;
        if (configured_mode != COFFEE_PUMP_INTERFACE_I2C ||
            actual_mode != COFFEE_PUMP_INTERFACE_I2C || !i2c_write_ack)
            return false;
        if (reg == COFFEE_PUMP_I2C_REGISTER_LEVEL)
            registers[reg] = value;
        if (reg == COFFEE_PUMP_I2C_REGISTER_COMMAND &&
            value == COFFEE_PUMP_I2C_COMMAND_RECALIBRATE)
            registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 0;
        if (reg == COFFEE_PUMP_I2C_REGISTER_COMMAND &&
            value == COFFEE_PUMP_I2C_COMMAND_SWITCH_UART) {
            if (!i2c_switch_ack) return false;
            actual_mode = COFFEE_PUMP_INTERFACE_UART;
        }
        return true;
    }
    bool uart_write_level(uint32_t percent) {
        event('0');
        ++uart_writes;
        if (configured_mode != COFFEE_PUMP_INTERFACE_UART ||
            actual_mode != COFFEE_PUMP_INTERFACE_UART || percent > 100U ||
            !uart_read_ack) return false;
        uart_level = static_cast<uint8_t>(percent);
        registers[COFFEE_PUMP_I2C_REGISTER_LEVEL] = uart_level;
        return true;
    }
    bool set_level(uint32_t percent) {
        const bool written = configured_mode == COFFEE_PUMP_INTERFACE_I2C ?
            link != nullptr && coffee_pump_link_i2c_write_level(
                *this, link, percent) : uart_write_level(percent);
        if (written && percent == 0U && preempt_during_zero) shot_start();
        return written;
    }
    bool uart_switch_to_i2c() {
        mode_switch_sent = false;
        if (preempt_before_switch_command) shot_start();
        if (!interface_switch_committed()) return false;
        mode_switch_sent = true;
        event('M');
        ++switch_calls;
        if (configured_mode != COFFEE_PUMP_INTERFACE_UART ||
            actual_mode != COFFEE_PUMP_INTERFACE_UART || !uart_switch_ack)
            return false;
        actual_mode = COFFEE_PUMP_INTERFACE_I2C;
        if (preempt_during_switch) shot_start();
        return true;
    }
    bool i2c_switch_to_uart() {
        mode_switch_sent = false;
        if (preempt_before_switch_command) shot_start();
        if (!interface_switch_committed()) return false;
        mode_switch_attempt_active = true;
        const bool switched = i2c_write_register(
            COFFEE_PUMP_I2C_REGISTER_COMMAND,
            COFFEE_PUMP_I2C_COMMAND_SWITCH_UART);
        mode_switch_attempt_active = false;
        if (switched) ++switch_calls;
        return switched;
    }
    bool mode_switch_was_sent() const { return mode_switch_sent; }
    bool persist_mode(uint8_t mode) {
        event('P');
        if (!persist_ok) return false;
        stored_mode = mode;
        stored = true;
        return true;
    }
};

struct FakePumpI2cSetTransport {
    FakeDimmerLink &link_io;
    coffee_pump_link_status_t *link;
    coffee_pump_strength_state_t *state;
    uint8_t requested;

    bool wait_command_gap() { return true; }
    bool latest_target(uint8_t *percent) {
        if (percent == nullptr) return false;
        *percent = requested;
        return true;
    }
    bool set_level(uint32_t percent) {
        return coffee_pump_link_i2c_write_level(link_io, link, percent);
    }
    void record_set_ack(uint32_t percent) {
        (void)coffee_pump_strength_record_set_ack(state, percent);
    }
};

static int test_dimmerlink_i2c_transport_and_migration() {
    coffee_pump_link_status_t link = {};
    FakeDimmerLink i2c = {};
    i2c.actual_mode = COFFEE_PUMP_INTERFACE_I2C;
    i2c.link = &link;
    i2c.registers[COFFEE_PUMP_I2C_REGISTER_STATUS] =
        COFFEE_PUMP_I2C_STATUS_READY;
    i2c.registers[COFFEE_PUMP_I2C_REGISTER_ERROR] = 0;
    i2c.registers[COFFEE_PUMP_I2C_REGISTER_VERSION] =
        COFFEE_PUMP_I2C_VERSION;
    i2c.registers[COFFEE_PUMP_I2C_REGISTER_LEVEL] = 25;
    i2c.registers[COFFEE_PUMP_I2C_REGISTER_FREQUENCY] = 50;
    i2c.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 1;
    CHECK(coffee_pump_link_i2c_probe(i2c, &link));
    CHECK(link.interface_mode == COFFEE_PUMP_INTERFACE_I2C &&
          link.interface_connected && link.dimmer_version_valid &&
          link.dimmer_version == COFFEE_PUMP_I2C_VERSION &&
          link.i2c_version_transfer_result_valid &&
          link.i2c_version_transfer_result == 0 &&
          !link.i2c_address_probe_result_valid &&
          i2c.version_transfer_calls == 1 && i2c.address_probe_calls == 0 &&
          link.dimmer_status_valid && link.dimmer_level_valid &&
          link.dimmer_level_percent == 25 &&
          link.dimmer_calibration_valid && link.dimmer_calibration_ready);

    uint8_t frequency = 0;
    uint8_t level = 0;
    CHECK(coffee_pump_link_i2c_read_frequency(i2c, &link, &frequency) &&
          frequency == 50);
    CHECK(coffee_pump_link_i2c_read_level(i2c, &link, &level) && level == 25);
    CHECK(coffee_pump_link_i2c_write_level(i2c, &link, 55) &&
          i2c.registers[COFFEE_PUMP_I2C_REGISTER_LEVEL] == 55 &&
          link.dimmer_level_valid && link.dimmer_level_percent == 55);
    coffee_pump_strength_state_t accepted_set_state = {};
    coffee_pump_strength_init(&accepted_set_state);
    coffee_pump_strength_worker_available(&accepted_set_state, true, nullptr);
    accepted_set_state.desired_percent = 68;
    accepted_set_state.desired_valid = 1;
    i2c.readback_level_override_valid = true;
    i2c.readback_level_override = 67;
    FakePumpI2cSetTransport accepted_set = {
        i2c, &link, &accepted_set_state, 68};
    CHECK(coffee_pump_strength_apply_target(accepted_set) ==
          COFFEE_PUMP_TRANSACTION_APPLIED);
    CHECK(accepted_set_state.acknowledged_valid &&
          accepted_set_state.acknowledged_percent == 68 &&
          link.dimmer_level_valid && link.dimmer_level_percent == 67 &&
          i2c.last_written_value == 68 &&
          link.interface_error[0] == '\0');
    i2c.readback_level_override = 101;
    CHECK(!coffee_pump_link_i2c_write_level(i2c, &link, 68) &&
          !link.dimmer_level_valid &&
          strcmp(link.interface_error, "invalid_dimmer_level") == 0);
    i2c.readback_level_override_valid = false;
    CHECK(coffee_pump_link_i2c_recalibrate(i2c, &link) &&
          i2c.last_written_register == COFFEE_PUMP_I2C_REGISTER_COMMAND &&
          i2c.last_written_value == COFFEE_PUMP_I2C_COMMAND_RECALIBRATE &&
          i2c.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] == 0);
    i2c.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 1;
    const unsigned writes_before_invalid = i2c.i2c_writes;
    CHECK(!coffee_pump_link_i2c_write_level(i2c, &link, 101) &&
          i2c.i2c_writes == writes_before_invalid &&
          strcmp(link.interface_error, "invalid_dimmer_level") == 0);

    i2c.i2c_write_ack = false;
    CHECK(!coffee_pump_link_i2c_write_level(i2c, &link, 40) &&
          !link.dimmer_level_valid &&
          strcmp(link.interface_error, "i2c_set_no_ack") == 0);
    i2c.i2c_write_ack = true;
    i2c.registers[COFFEE_PUMP_I2C_REGISTER_LEVEL] = 0xff;
    CHECK(!coffee_pump_link_i2c_read_level(i2c, &link, &level) &&
          !link.dimmer_level_valid &&
          strcmp(link.interface_error, "invalid_dimmer_level") == 0);

    FakeDimmerLink invalid_version = {};
    invalid_version.actual_mode = COFFEE_PUMP_INTERFACE_I2C;
    coffee_pump_link_status_t invalid_link = {};
    invalid_version.registers[COFFEE_PUMP_I2C_REGISTER_STATUS] = 1;
    invalid_version.registers[COFFEE_PUMP_I2C_REGISTER_ERROR] = 0;
    invalid_version.registers[COFFEE_PUMP_I2C_REGISTER_VERSION] = 2;
    invalid_version.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 1;
    invalid_version.registers[COFFEE_PUMP_I2C_REGISTER_LEVEL] = 0;
    CHECK(!coffee_pump_link_i2c_probe(invalid_version, &invalid_link) &&
          invalid_link.interface_mode == COFFEE_PUMP_INTERFACE_UNKNOWN &&
          !invalid_link.interface_connected &&
          invalid_link.i2c_version_transfer_result_valid &&
          invalid_link.i2c_version_transfer_result == 0 &&
          !invalid_link.i2c_address_probe_result_valid &&
          invalid_version.address_probe_calls == 0 &&
          strcmp(invalid_link.interface_error,
                 "invalid_dimmer_version") == 0);

    FakeDimmerLink failed_version = {};
    failed_version.actual_mode = COFFEE_PUMP_INTERFACE_I2C;
    failed_version.version_transfer_result = 0x107;  // ESP_ERR_TIMEOUT
    failed_version.address_probe_result = 0x105;     // ESP_ERR_NOT_FOUND
    coffee_pump_link_status_t failed_version_link = {};
    CHECK(!coffee_pump_link_i2c_probe(failed_version, &failed_version_link) &&
          failed_version.version_transfer_calls == 1 &&
          failed_version.address_probe_calls == 1 &&
          failed_version_link.i2c_version_transfer_result_valid &&
          failed_version_link.i2c_version_transfer_result == 0x107 &&
          failed_version_link.i2c_address_probe_result_valid &&
          failed_version_link.i2c_address_probe_result == 0x105 &&
          !failed_version_link.interface_connected &&
          strcmp(failed_version_link.interface_error,
                 "i2c_version_no_ack") == 0);

    FakeDimmerLink invalid_status = {};
    invalid_status.actual_mode = COFFEE_PUMP_INTERFACE_I2C;
    coffee_pump_link_status_t invalid_status_link = {};
    invalid_status.registers[COFFEE_PUMP_I2C_REGISTER_STATUS] = 0x80;
    invalid_status.registers[COFFEE_PUMP_I2C_REGISTER_ERROR] = 0;
    invalid_status.registers[COFFEE_PUMP_I2C_REGISTER_VERSION] = 1;
    invalid_status.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 1;
    invalid_status.registers[COFFEE_PUMP_I2C_REGISTER_LEVEL] = 0;
    CHECK(!coffee_pump_link_i2c_probe(invalid_status, &invalid_status_link) &&
          invalid_status_link.interface_mode == COFFEE_PUMP_INTERFACE_UNKNOWN &&
          strcmp(invalid_status_link.interface_error,
                 "invalid_i2c_status") == 0);

    FakeDimmerLink bad_frequency = {};
    bad_frequency.actual_mode = COFFEE_PUMP_INTERFACE_I2C;
    bad_frequency.configured_mode = COFFEE_PUMP_INTERFACE_I2C;
    coffee_pump_link_status_t bad_frequency_link = {};
    bad_frequency_link.dimmer_version_valid = 1;
    bad_frequency_link.dimmer_version = COFFEE_PUMP_I2C_VERSION;
    bad_frequency.registers[COFFEE_PUMP_I2C_REGISTER_STATUS] = 1;
    bad_frequency.registers[COFFEE_PUMP_I2C_REGISTER_ERROR] = 0;
    bad_frequency.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 1;
    bad_frequency.registers[COFFEE_PUMP_I2C_REGISTER_FREQUENCY] = 0xff;
    CHECK(!coffee_pump_link_i2c_read_frequency(
        bad_frequency, &bad_frequency_link, &frequency) &&
        strcmp(bad_frequency_link.interface_error,
               "invalid_frequency_register") == 0);
    bad_frequency.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 0;
    CHECK(!coffee_pump_link_i2c_read_frequency(
        bad_frequency, &bad_frequency_link, &frequency) &&
        !bad_frequency_link.dimmer_calibration_ready &&
        strcmp(bad_frequency_link.interface_error,
               "calibration_in_progress") == 0);
    bad_frequency.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 1;
    bad_frequency.registers[COFFEE_PUMP_I2C_REGISTER_STATUS] = 0;
    bad_frequency.registers[COFFEE_PUMP_I2C_REGISTER_FREQUENCY] = 50;
    CHECK(!coffee_pump_link_i2c_read_frequency(
        bad_frequency, &bad_frequency_link, &frequency) &&
        strcmp(bad_frequency_link.interface_error, "dimmer_not_ready") == 0);

    FakeDimmerLink boot_mismatch = {};
    coffee_pump_link_status_t boot_link = {};
    boot_mismatch.registers[COFFEE_PUMP_I2C_REGISTER_STATUS] = 1;
    boot_mismatch.registers[COFFEE_PUMP_I2C_REGISTER_ERROR] = 0;
    boot_mismatch.registers[COFFEE_PUMP_I2C_REGISTER_VERSION] = 1;
    boot_mismatch.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 1;
    boot_mismatch.registers[COFFEE_PUMP_I2C_REGISTER_LEVEL] = 33;
    boot_link.selected_interface_mode = COFFEE_PUMP_INTERFACE_I2C;
    CHECK(coffee_pump_link_boot_probe_selected(boot_mismatch,
        COFFEE_PUMP_INTERFACE_I2C, &boot_link));
    CHECK(boot_link.selected_interface_mode == COFFEE_PUMP_INTERFACE_I2C &&
          boot_link.interface_mode == COFFEE_PUMP_INTERFACE_UART &&
          boot_link.interface_connected && boot_mismatch.switch_calls == 0 &&
          !boot_mismatch.stored);

    FakeDimmerLink uart_to_i2c = {};
    coffee_pump_link_status_t uart_link = {};
    uart_to_i2c.link = &uart_link;
    uart_link.selected_interface_mode = COFFEE_PUMP_INTERFACE_UART;
    uart_link.interface_selection_persisted = 1;
    uart_link.interface_mode = COFFEE_PUMP_INTERFACE_UART;
    uart_link.interface_connected = 1;
    uart_to_i2c.registers[COFFEE_PUMP_I2C_REGISTER_STATUS] = 1;
    uart_to_i2c.registers[COFFEE_PUMP_I2C_REGISTER_ERROR] = 0;
    uart_to_i2c.registers[COFFEE_PUMP_I2C_REGISTER_VERSION] = 1;
    uart_to_i2c.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 1;
    uart_to_i2c.registers[COFFEE_PUMP_I2C_REGISTER_LEVEL] = 10;
    CHECK(coffee_pump_link_select_interface(uart_to_i2c,
        COFFEE_PUMP_INTERFACE_I2C, &uart_link));
    CHECK(uart_link.selected_interface_mode == COFFEE_PUMP_INTERFACE_I2C &&
          uart_link.interface_selection_persisted &&
          uart_link.interface_mode == COFFEE_PUMP_INTERFACE_I2C &&
          uart_link.interface_connected && uart_link.dimmer_level_percent == 0 &&
          uart_to_i2c.stored_mode == COFFEE_PUMP_INTERFACE_I2C);
    CHECK(uart_to_i2c.event_count >= 4 && uart_to_i2c.events[0] == 'P' &&
          uart_to_i2c.events[1] == 'w' && uart_to_i2c.events[2] == '0' &&
          uart_to_i2c.events[3] == 'w');
    size_t switch_index = uart_to_i2c.event_count;
    size_t i2c_probe_index = uart_to_i2c.event_count;
    for (size_t i = 0; i < uart_to_i2c.event_count; ++i) {
        if (uart_to_i2c.events[i] == 'M' && switch_index == uart_to_i2c.event_count)
            switch_index = i;
        if (uart_to_i2c.events[i] == 'i' && i > switch_index &&
            i2c_probe_index == uart_to_i2c.event_count) i2c_probe_index = i;
    }
    CHECK(switch_index < i2c_probe_index && uart_to_i2c.switch_calls == 1);

    FakeDimmerLink i2c_to_uart = {};
    coffee_pump_link_status_t i2c_link = {};
    i2c_to_uart.link = &i2c_link;
    i2c_to_uart.actual_mode = COFFEE_PUMP_INTERFACE_I2C;
    i2c_to_uart.configured_mode = COFFEE_PUMP_INTERFACE_I2C;
    i2c_to_uart.registers[COFFEE_PUMP_I2C_REGISTER_STATUS] = 1;
    i2c_to_uart.registers[COFFEE_PUMP_I2C_REGISTER_ERROR] = 0;
    i2c_to_uart.registers[COFFEE_PUMP_I2C_REGISTER_VERSION] = 1;
    i2c_to_uart.registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 1;
    i2c_to_uart.registers[COFFEE_PUMP_I2C_REGISTER_LEVEL] = 70;
    i2c_link.selected_interface_mode = COFFEE_PUMP_INTERFACE_I2C;
    i2c_link.interface_selection_persisted = 1;
    i2c_link.interface_mode = COFFEE_PUMP_INTERFACE_I2C;
    i2c_link.interface_connected = 1;
    i2c_link.dimmer_version_valid = 1;
    i2c_link.dimmer_version = COFFEE_PUMP_I2C_VERSION;
    CHECK(coffee_pump_link_select_interface(i2c_to_uart,
        COFFEE_PUMP_INTERFACE_UART, &i2c_link));
    CHECK(i2c_link.selected_interface_mode == COFFEE_PUMP_INTERFACE_UART &&
          i2c_link.interface_mode == COFFEE_PUMP_INTERFACE_UART &&
          i2c_link.interface_connected && i2c_to_uart.switch_calls == 1 &&
          i2c_to_uart.last_written_register ==
              COFFEE_PUMP_I2C_REGISTER_COMMAND &&
          i2c_to_uart.last_written_value ==
              COFFEE_PUMP_I2C_COMMAND_SWITCH_UART);

    FakeDimmerLink switch_nack = {};
    coffee_pump_link_status_t switch_nack_link = {};
    switch_nack.link = &switch_nack_link;
    switch_nack.uart_switch_ack = false;
    switch_nack_link.selected_interface_mode = COFFEE_PUMP_INTERFACE_UART;
    switch_nack_link.interface_selection_persisted = 1;
    switch_nack_link.interface_mode = COFFEE_PUMP_INTERFACE_UART;
    switch_nack_link.interface_connected = 1;
    CHECK(!coffee_pump_link_select_interface(switch_nack,
        COFFEE_PUMP_INTERFACE_I2C, &switch_nack_link));
    CHECK(switch_nack_link.selected_interface_mode == COFFEE_PUMP_INTERFACE_I2C &&
          switch_nack_link.interface_mode == COFFEE_PUMP_INTERFACE_UART &&
          switch_nack_link.interface_connected &&
          !switch_nack_link.interface_migration_ack_uncertain &&
          strcmp(switch_nack_link.interface_error,
                 "interface_switch_no_ack") == 0);

    FakeDimmerLink persistence_failure = {};
    coffee_pump_link_status_t persistence_link = {};
    persistence_failure.persist_ok = false;
    persistence_link.selected_interface_mode = COFFEE_PUMP_INTERFACE_UART;
    persistence_link.interface_mode = COFFEE_PUMP_INTERFACE_UART;
    persistence_link.interface_connected = 1;
    CHECK(!coffee_pump_link_select_interface(persistence_failure,
        COFFEE_PUMP_INTERFACE_I2C, &persistence_link));
    CHECK(persistence_link.selected_interface_mode ==
          COFFEE_PUMP_INTERFACE_UART);
    CHECK(persistence_failure.switch_calls == 0 &&
          persistence_failure.uart_writes == 0);
    CHECK(strcmp(persistence_link.interface_error,
                 "selection_persist_failed") == 0);

    coffee_pump_strength_state_t state = {};
    coffee_pump_strength_init(&state);
    coffee_pump_strength_worker_available(&state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&state, "espresso", 1, 60));
    CHECK(coffee_pump_strength_interface_request(&state,
        COFFEE_PUMP_INTERFACE_I2C, state.idle_generation));
    uint8_t requested = 0;
    CHECK(coffee_pump_strength_interface_take(&state, &requested) == 1 &&
          requested == COFFEE_PUMP_INTERFACE_I2C &&
          state.interface_request_active);
    coffee_pump_strength_interface_finish(&state);
    CHECK(!state.interface_request_active &&
          !coffee_pump_strength_interface_request(&state,
              COFFEE_PUMP_INTERFACE_I2C, state.idle_generation - 1U));
    CHECK(coffee_pump_strength_interface_request(&state,
        COFFEE_PUMP_INTERFACE_UART, state.idle_generation));
    CHECK(coffee_pump_strength_begin_shot(&state, "fenced-shot", "espresso",
                                           1, 60));
    CHECK(coffee_pump_strength_interface_take(&state, &requested) == -1 &&
          !state.interface_request_pending);
    return 0;
}

static bool prepare_fenced_interface_change(
    coffee_pump_strength_state_t *state, FakeDimmerLink *adapter,
    coffee_pump_link_status_t *link) {
    coffee_pump_strength_init(state);
    coffee_pump_strength_worker_available(state, true, nullptr);
    if (!coffee_pump_strength_select_recipe(state, "espresso", 1, 60))
        return false;
    if (!coffee_pump_strength_interface_request(state,
            COFFEE_PUMP_INTERFACE_I2C, state->idle_generation)) return false;
    uint8_t mode = COFFEE_PUMP_INTERFACE_UNKNOWN;
    if (coffee_pump_strength_interface_take(state, &mode) != 1 ||
        mode != COFFEE_PUMP_INTERFACE_I2C) return false;
    adapter->owner_state = state;
    adapter->link = link;
    link->selected_interface_mode = COFFEE_PUMP_INTERFACE_UART;
    link->interface_selection_persisted = 1;
    link->interface_mode = COFFEE_PUMP_INTERFACE_UART;
    link->interface_connected = 1;
    adapter->registers[COFFEE_PUMP_I2C_REGISTER_STATUS] =
        COFFEE_PUMP_I2C_STATUS_READY;
    adapter->registers[COFFEE_PUMP_I2C_REGISTER_ERROR] = 0;
    adapter->registers[COFFEE_PUMP_I2C_REGISTER_VERSION] =
        COFFEE_PUMP_I2C_VERSION;
    adapter->registers[COFFEE_PUMP_I2C_REGISTER_CALIBRATION] = 1;
    adapter->registers[COFFEE_PUMP_I2C_REGISTER_LEVEL] = 10;
    return true;
}

static int test_dimmerlink_interface_change_is_preempted_by_shot() {
    coffee_pump_strength_state_t zero_state = {};
    coffee_pump_link_status_t zero_link = {};
    FakeDimmerLink during_zero = {};
    CHECK(prepare_fenced_interface_change(&zero_state, &during_zero,
                                           &zero_link));
    during_zero.preempt_during_zero = true;
    CHECK(!coffee_pump_link_select_interface(during_zero,
        COFFEE_PUMP_INTERFACE_I2C, &zero_link));
    CHECK(zero_state.shot_active && zero_state.interface_request_cancelled &&
          during_zero.actual_mode == COFFEE_PUMP_INTERFACE_UART &&
          during_zero.switch_calls == 0 && !during_zero.mode_switch_sent &&
          zero_link.selected_interface_mode == COFFEE_PUMP_INTERFACE_I2C &&
          zero_link.interface_mode == COFFEE_PUMP_INTERFACE_UART &&
          strcmp(zero_link.interface_error,
                 "interface_change_preempted") == 0);

    coffee_pump_strength_state_t gap_state = {};
    coffee_pump_link_status_t gap_link = {};
    FakeDimmerLink during_gap = {};
    CHECK(prepare_fenced_interface_change(&gap_state, &during_gap, &gap_link));
    during_gap.preempt_during_second_gap = true;
    CHECK(!coffee_pump_link_select_interface(during_gap,
        COFFEE_PUMP_INTERFACE_I2C, &gap_link));
    CHECK(gap_state.shot_active && gap_state.interface_request_cancelled &&
          during_gap.actual_mode == COFFEE_PUMP_INTERFACE_UART &&
          during_gap.switch_calls == 0 && !during_gap.mode_switch_sent &&
          gap_link.interface_mode == COFFEE_PUMP_INTERFACE_UART);

    coffee_pump_strength_state_t before_command_state = {};
    coffee_pump_link_status_t before_command_link = {};
    FakeDimmerLink before_command = {};
    CHECK(prepare_fenced_interface_change(&before_command_state,
        &before_command, &before_command_link));
    before_command.preempt_before_switch_command = true;
    CHECK(!coffee_pump_link_select_interface(before_command,
        COFFEE_PUMP_INTERFACE_I2C, &before_command_link));
    CHECK(before_command_state.shot_active &&
          before_command.actual_mode == COFFEE_PUMP_INTERFACE_UART &&
          before_command.switch_calls == 0 &&
          !before_command.mode_switch_sent &&
          before_command_link.interface_mode == COFFEE_PUMP_INTERFACE_UART &&
          !before_command_link.interface_migration_ack_uncertain &&
          strcmp(before_command_link.interface_error,
                 "interface_change_preempted") == 0);

    coffee_pump_strength_state_t during_command_state = {};
    coffee_pump_link_status_t during_command_link = {};
    FakeDimmerLink during_command = {};
    CHECK(prepare_fenced_interface_change(&during_command_state,
        &during_command, &during_command_link));
    during_command.preempt_during_switch = true;
    CHECK(coffee_pump_link_select_interface(during_command,
        COFFEE_PUMP_INTERFACE_I2C, &during_command_link));
    CHECK(during_command_state.shot_active &&
          !during_command_state.interface_request_cancelled &&
          during_command.actual_mode == COFFEE_PUMP_INTERFACE_I2C &&
          during_command.switch_calls == 1 &&
          during_command.mode_switch_sent &&
          during_command_link.selected_interface_mode ==
              COFFEE_PUMP_INTERFACE_I2C &&
          during_command_link.interface_mode == COFFEE_PUMP_INTERFACE_I2C &&
          during_command_link.interface_connected);
    return 0;
}

struct FakeStartupTransport {
    uint8_t frequencies[64] = {};
    bool frequency_acks[64] = {};
    uint8_t levels[64] = {};
    bool level_acks[64] = {};
    uint64_t command_times_us[128] = {};
    uint8_t events[128] = {};
    size_t command_count = 0;
    size_t frequency_count = 0;
    size_t level_count = 0;
    uint64_t now = 0;
    uint64_t last_command = 0;
    uint64_t deadline = 0;
    uint64_t prime_lease_us = 3000000U;
    uint8_t current_level = 0;
    const char *set_error = "set_no_ack";
    coffee_brew_input_t *safety_input = nullptr;
    const char *error = nullptr;
    bool has_command = false;
    bool active = true;
    bool pump_on = false;
    unsigned start_pump_calls = 0;
    unsigned set_calls = 0;
    bool first_set_ack = true;
    bool later_set_ack = true;
    bool post_calibration_zero_required = false;
    bool reset_write_ok = true;
    bool preempt_after_next_gap = false;
    bool preempt_after_reset = false;
    bool preempt_after_level_read = false;
    bool steam_after_wait = false;

    bool gate_safe() const {
        return safety_input == nullptr || coffee_brew_startup_prime_safe(
            safety_input, now, false, false, false, false);
    }

    void transmit(uint8_t event) {
        events[command_count] = event;
        command_times_us[command_count++] = now;
        last_command = now;
        has_command = true;
    }
    bool startup_current() const {
        return active && (deadline == 0 || now < deadline) && gate_safe();
    }
    bool wait_command_gap() {
        if (has_command && now - last_command < 100000U)
            now = last_command + 100000U;
        if (preempt_after_next_gap) {
            preempt_after_next_gap = false;
            active = false;
        }
        return true;
    }
    bool set_level(uint32_t percent) {
        transmit('S');
        const bool acknowledged = set_calls++ == 0 ? first_set_ack :
                                                      later_set_ack;
        if (!acknowledged) {
            now += 200000U;
            error = set_error;
            return false;
        }
        current_level = static_cast<uint8_t>(percent);
        error = nullptr;
        return true;
    }
    bool start_pump() {
        ++start_pump_calls;
        pump_on = true;
        deadline = now + prime_lease_us;
        return true;
    }
    bool post_calibration_zero_set_required() const {
        return post_calibration_zero_required;
    }
    uint64_t now_us() const { return now; }
    void wait_us(uint32_t duration) {
        now += duration;
        if (steam_after_wait && safety_input != nullptr)
            safety_input->steam_mode = 1;
    }
    bool reset() {
        transmit('R');
        if (!reset_write_ok) {
            error = "reset_write_failed";
            return false;
        }
        if (preempt_after_reset) active = false;
        return true;
    }
    bool read_frequency(uint8_t *value) {
        transmit('F');
        const size_t index = frequency_count++;
        if (!frequency_acks[index]) {
            now += 200000U;
            error = "frequency_no_ack";
            return false;
        }
        *value = frequencies[index] == 0 ? 49 : frequencies[index];
        error = nullptr;
        return true;
    }
    void invalid_frequency(uint8_t) { error = "implausible_frequency"; }
    bool read_level(uint8_t *value) {
        transmit('G');
        const size_t index = level_count++;
        if (!level_acks[index]) {
            now += 200000U;
            error = "get_no_ack";
            return false;
        }
        const uint8_t level = levels[index];
        *value = level;
        current_level = level;
        if (preempt_after_level_read) {
            preempt_after_level_read = false;
            active = false;
        }
        error = nullptr;
        return true;
    }
    const char *last_error() const {
        return error == nullptr ? "frequency_no_ack" : error;
    }
    bool command_gaps_valid() const {
        for (size_t i = 1; i < command_count; ++i) {
            if (command_times_us[i] - command_times_us[i - 1] < 100000U)
                return false;
        }
        return true;
    }
};

struct FakeNotification {
    uint32_t waits = 0;
    bool pending = false;
    void give() { pending = true; }
    bool take() {
        ++waits;
        const bool ready = pending;
        pending = false;
        return ready;
    }
};

#define FLOW_CHECK(value) do { \
    if (!(value)) { \
        fprintf(stderr, "FLOW FAIL line %d: %s\n", __LINE__, #value); \
        return false; \
    } \
} while (0)

static bool test_native_flow_controller() {
    coffee_pump_strength_state_t state = {};
    coffee_pump_strength_init(&state);
    coffee_pump_strength_worker_available(&state, true, nullptr);
    FLOW_CHECK(state.flow_enabled && state.flow_delay_ms == 2750 &&
               state.flow_revision == 0);
    FLOW_CHECK(fabsf(state.flow_settings.drive_exponent - 1.7822627f) < 0.00001f &&
               fabsf(state.flow_settings.pressure_coefficient_per_bar -
                     0.1591696f) < 0.000001f &&
               state.flow_settings.delay_learning_rate == 0.1f &&
               state.flow_settings.log_flow_observation_noise_sd == 0.08f &&
               state.flow_settings.learning_window_shots == 10U &&
               state.flow_settings.handoff_pressure_mbar == 4000U);
    FLOW_CHECK(coffee_pump_strength_select_recipe(&state, "espresso", 1, 60));
    coffee_pump_flow_settings_t invalid_settings = state.flow_settings;
    invalid_settings.drive_exponent = 11.0f;
    FLOW_CHECK(!coffee_pump_strength_flow_configure_settings(
        &state, &invalid_settings, 0));
    FLOW_CHECK(state.flow_revision == 0);

    coffee_pump_strength_state_t frozen = {};
    coffee_pump_strength_init(&frozen);
    coffee_pump_strength_worker_available(&frozen, true, nullptr);
    FLOW_CHECK(coffee_pump_strength_select_recipe(&frozen, "espresso", 1, 60));
    coffee_pump_flow_settings_t future = frozen.flow_settings;
    future.delay_ms = 2750U;
    future.handoff_pressure_mbar = 4500U;
    FLOW_CHECK(coffee_pump_strength_flow_configure_settings(
        &frozen, &future, 0U));
    FLOW_CHECK(coffee_pump_strength_begin_shot(&frozen, "next-shot",
        "espresso", 1, 60));
    const coffee_pump_flow_settings_t active = frozen.flow.settings;
    coffee_pump_flow_learning_state_t learned = {};
    coffee_pump_flow_learning_state_default(&future, &learned);
    learned.mean_drive_exponent = 2.1f;
    learned.mean_pressure_coefficient_per_bar = 0.2f;
    learned.delay_ms = 1250U;
    FLOW_CHECK(!coffee_pump_strength_flow_learning_promote(&frozen,
        "next-shot", 1U, 1U, &learned));
    FLOW_CHECK(coffee_pump_strength_flow_learning_promote(&frozen,
        "previous-shot", 1U, 1U, &learned));
    FLOW_CHECK(frozen.flow.settings.drive_exponent == active.drive_exponent &&
        frozen.flow.settings.pressure_coefficient_per_bar ==
            active.pressure_coefficient_per_bar &&
        frozen.flow.settings.handoff_pressure_mbar ==
            active.handoff_pressure_mbar &&
        frozen.flow.delay_ms == active.delay_ms &&
        frozen.flow_settings.drive_exponent == 2.1f &&
        frozen.flow_settings.pressure_coefficient_per_bar == 0.2f &&
        frozen.flow_delay_ms == 1250U);
    FLOW_CHECK(!coffee_pump_strength_flow_learning_promote(&frozen,
        "previous-shot", 0U, 1U, &learned));
    future = frozen.flow_settings;
    future.drive_exponent = 1.5f;
    future.handoff_pressure_mbar = 5000U;
    FLOW_CHECK(coffee_pump_strength_flow_configure_settings(
        &frozen, &future, 1U) && frozen.flow_revision == 2U &&
        frozen.flow.settings.drive_exponent == active.drive_exponent &&
        frozen.flow.settings.handoff_pressure_mbar ==
            active.handoff_pressure_mbar);

    coffee_pump_flow_model_t model = {};
    model.flow_valid = 1;
    model.pressure_valid = 1;
    for (uint8_t index = 0; index < COFFEE_PUMP_FLOW_CALIBRATION_POINTS;
         ++index) {
        model.flow_cg_s[index] = static_cast<uint16_t>((index + 1U) * 100U);
        model.pressure_mbar[index] = index < 5U ?
            static_cast<uint16_t>((index + 1U) * 1600U) : 10000U;
    }
    FLOW_CHECK(fabsf(coffee_pump_flow_model_flow_at(&model, 25.0f) - 2.5f) <
               0.001f);
    FLOW_CHECK(fabsf(coffee_pump_flow_model_inverse_flow(&model, 2.5f) -
                     25.0f) < 0.001f);
    FLOW_CHECK(coffee_pump_flow_model_max_flow(&model) == 10.0f);
    FLOW_CHECK(fabsf(coffee_pump_flow_model_pressure_drive(&model, 10000.0f) -
                     60.0f) < 0.001f);
    FLOW_CHECK(fabsf(coffee_pump_flow_model_pressure_drive(&model,
                     10001.0f) - 60.0f) < 0.001f);
    const float expected_flow = 10.0f * powf(0.8f,
        state.flow_settings.drive_exponent) * expf(-
        state.flow_settings.pressure_coefficient_per_bar * 10.0f);
    const float flow_below_h_point = coffee_pump_flow_model_predict(&model,
        80.0f, 1330.0f, state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    const float flow_at_h_point = coffee_pump_flow_model_predict(&model,
        80.0f, 1331.0f, state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    const float flow_above_h_point = coffee_pump_flow_model_predict(&model,
        80.0f, 1332.0f, state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    FLOW_CHECK(fabsf(coffee_pump_flow_model_predict(&model, 80.0f,
                     10000.0f, state.flow_settings.drive_exponent,
                     state.flow_settings.pressure_coefficient_per_bar) -
                     expected_flow) < 0.001f);
    FLOW_CHECK(flow_below_h_point > flow_at_h_point &&
               flow_at_h_point > flow_above_h_point &&
               flow_below_h_point - flow_above_h_point < 0.01f);
    FLOW_CHECK(fabsf(coffee_pump_flow_model_target_drive(&model,
                     expected_flow, 10000.0f,
                     state.flow_settings.drive_exponent,
                     state.flow_settings.pressure_coefficient_per_bar) -
                     80.0f) < 0.001f);
    FLOW_CHECK(coffee_pump_flow_model_predict(&model, 100.0f, 0.0f,
                     state.flow_settings.drive_exponent,
                     state.flow_settings.pressure_coefficient_per_bar) == 10.0f);
    FLOW_CHECK(coffee_pump_flow_model_predict(&model, 80.0f, 11193.0f,
                     state.flow_settings.drive_exponent,
                     state.flow_settings.pressure_coefficient_per_bar) > 0.0f);
    coffee_pump_flow_model_t measured_model = {};
    measured_model.flow_valid = measured_model.pressure_valid = 1U;
    const uint16_t measured_flow[10] =
        {0, 0, 0, 0, 299, 706, 931, 960, 1053, 995};
    const uint16_t measured_pressure[10] =
        {887, 655, 439, 1331, 1251, 1110, 830, 4934, 11170, 11193};
    for (uint8_t index = 0; index < 10U; ++index) {
        measured_model.flow_cg_s[index] = measured_flow[index];
        measured_model.pressure_mbar[index] = measured_pressure[index];
    }
    FLOW_CHECK(coffee_pump_flow_model_flow_at(&measured_model, 40.0f) == 0.0f);
    FLOW_CHECK(coffee_pump_flow_model_max_flow(&measured_model) == 10.53f);
    FLOW_CHECK(coffee_pump_flow_model_predict(&measured_model, 100.0f, 0.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar) == 10.53f);
    const float measured_below = coffee_pump_flow_model_predict(
        &measured_model, 80.0f, 1330.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    const float measured_at = coffee_pump_flow_model_predict(
        &measured_model, 80.0f, 1331.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    const float measured_above = coffee_pump_flow_model_predict(
        &measured_model, 80.0f, 1332.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    FLOW_CHECK(measured_below > measured_at && measured_at > measured_above &&
               measured_below - measured_above < 0.01f);
    const float target_drive = coffee_pump_flow_model_target_drive(
        &measured_model, 1.33f, 1331.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar);
    FLOW_CHECK(target_drive > 0.0f && target_drive < 100.0f &&
        fabsf(coffee_pump_flow_model_predict(&measured_model, target_drive,
            1331.0f, state.flow_settings.drive_exponent,
            state.flow_settings.pressure_coefficient_per_bar) - 1.33f) <
            0.001f);
    FLOW_CHECK(coffee_pump_flow_model_estimated_opv_mbar(&measured_model) ==
        11193 && coffee_pump_flow_model_effective_pressure_limit_mbar(
            &measured_model, 12000) == 10693);
    FLOW_CHECK(coffee_pump_flow_model_predict(&measured_model, 100.0f, 11193.0f,
        state.flow_settings.drive_exponent,
        state.flow_settings.pressure_coefficient_per_bar) > 0.0f);
    model.flow_cg_s[2] = 150U;
    FLOW_CHECK(coffee_pump_flow_model_flow_at(&model, 30.0f) == 2.0f &&
               model.flow_cg_s[2] == 150U);
    model.flow_cg_s[2] = 300U;

    // Compare scale evidence with delayed, acknowledged drive/pressure history.
    // A constant multiplicative error should converge without accumulating a
    // volume deficit, and must never change the permanent model or posterior.
    coffee_pump_flow_settings_t error_settings = state.flow_settings;
    error_settings.delay_ms = 1500U;
    coffee_pump_flow_learning_state_t error_prior = {};
    error_prior.valid = 1;
    const auto frozen_error_settings = error_settings;
    const auto frozen_error_prior = error_prior;
    coffee_pump_flow_learner_t error_history = {};
    coffee_pump_flow_error_t error = {};
    uint32_t error_sequence = 0;
    for (uint64_t at = 1000000ULL; at <= 12000000ULL; at += 100000ULL) {
        const float drive = 60.0f + 15.0f * sinf(at / 1000000.0f);
        const int32_t pressure = 3000 + static_cast<int32_t>(
            1000.0f * cosf(at / 1000000.0f));
        (void)coffee_pump_flow_learner_record_prediction(&error_history,
            coffee_pump_flow_model_flow_at(&model, drive), pressure, at,
            ++error_sequence, 1, 1, 1, true, true, false);
        if (at < 3000000ULL || at % 500000ULL != 0U) continue;
        float source_flow = 0.0f, source_pressure = 0.0f;
        FLOW_CHECK(coffee_pump_flow_history_at(&error_history,
            at - 1500000ULL, &source_flow, &source_pressure));
        const float observed = 1.10f * 10.0f * powf(source_flow / 10.0f,
            error_settings.drive_exponent) * expf(
                -error_settings.pressure_coefficient_per_bar * source_pressure / 1000.0f);
        FLOW_CHECK(coffee_pump_flow_error_observe(&error, &error_history,
            &model, &error_settings, &error_prior, observed, at,
            1500000ULL, 9500));
    }
    FLOW_CHECK(fabsf(expf(error.log_ratio) - 1.10f) < 0.002f &&
        error.variance > 0.0f && error.variance < 0.0064f);
    const auto accepted_error = error;
    FLOW_CHECK(!coffee_pump_flow_error_observe(&error, &error_history,
        &model, &error_settings, &error_prior, 1.0f, 12000000ULL, 1500000ULL, 9500));
    FLOW_CHECK(!coffee_pump_flow_error_observe(&error, &error_history,
        &model, &error_settings, &error_prior, 1.0f, 12100000ULL, 1500000ULL, 9500));
    FLOW_CHECK(!coffee_pump_flow_error_observe(&error, &error_history,
        &model, &error_settings, &error_prior, NAN, 12500000ULL, 1500000ULL, 9500));
    coffee_pump_flow_error_t unqualified_error = {};
    FLOW_CHECK(!coffee_pump_flow_error_observe(&unqualified_error, &error_history,
        &model, &error_settings, &error_prior, 1.0f, 12000000ULL, 11000000ULL, 9500));
    FLOW_CHECK(!coffee_pump_flow_error_observe(&unqualified_error, &error_history,
        &model, &error_settings, &error_prior, 1.0f, 12000000ULL, 1500000ULL, 1000));
    FLOW_CHECK(!coffee_pump_flow_error_observe(&unqualified_error, nullptr,
        &model, &error_settings, &error_prior, 1.0f, 12000000ULL, 1500000ULL, 9500));
    FLOW_CHECK(memcmp(&error, &accepted_error, sizeof(error)) == 0 &&
        memcmp(&error_settings, &frozen_error_settings, sizeof(error_settings)) == 0 &&
        memcmp(&error_prior, &frozen_error_prior, sizeof(error_prior)) == 0);
    coffee_pump_flow_error_t low_noise = {}, high_noise = {};
    FLOW_CHECK(coffee_pump_flow_error_observe(&low_noise, &error_history,
        &model, &error_settings, &error_prior, 2.0f, 12000000ULL, 1500000ULL, 9500));
    error_settings.log_flow_observation_noise_sd = 0.4f;
    FLOW_CHECK(coffee_pump_flow_error_observe(&high_noise, &error_history,
        &model, &error_settings, &error_prior, 2.0f, 12000000ULL, 1500000ULL, 9500));
    FLOW_CHECK(fabsf(high_noise.log_ratio) < fabsf(low_noise.log_ratio));

    coffee_pump_flow_handoff_detector_t handoff = {};
    uint64_t detected_handoff_us = 0U;
    FLOW_CHECK(!coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 500000U, 450000U, 1U, 400000U,
        4500, true, true, true, 1U, 400000U, 150, &detected_handoff_us));
    FLOW_CHECK(!coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 500000U, 500000U, 2U, 500000U,
        3999, true, false, false, 0U, 0U, 0, &detected_handoff_us));
    FLOW_CHECK(coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 500000U, 600000U, 3U, 600000U,
        4000, true, false, false, 0U, 0U, 0, &detected_handoff_us) &&
        detected_handoff_us == 600000U);
    FLOW_CHECK(coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 500000U, 700000U, 4U, 700000U,
        0, false, true, true, 1U, 700000U, 200,
        &detected_handoff_us) && detected_handoff_us == 600000U);
    coffee_pump_flow_handoff_reset(&handoff);
    FLOW_CHECK(!handoff.complete && handoff.complete_us == 0U);
    FLOW_CHECK(!coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 800000U, 800000U, 1U, 700000U,
        4500, true, true, true, 1U, 700000U, 150,
        &detected_handoff_us));
    FLOW_CHECK(!coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 800000U, 1500000U, 2U, 800000U,
        3000, true, true, true, 2U, 800000U, 120,
        &detected_handoff_us));
    FLOW_CHECK(coffee_pump_flow_handoff_observe(&handoff,
        &state.flow_settings, 1.2f, 800000U, 900000U, 3U, 900000U,
        3000, true, true, true, 3U, 900000U, 120,
        &detected_handoff_us) && detected_handoff_us == 900000U);

    coffee_pump_flow_settings_t settings = state.flow_settings;
    coffee_pump_flow_controller_t flow = {};
    coffee_pump_flow_controller_begin_shot(&flow, &settings,
        36.0f, 30.0f, 60);
    uint8_t requested = 60;
    bool changed = coffee_pump_flow_controller_observe(&flow, true, false,
        60, true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 2100000ULL, 100,
        2100000ULL, &requested, 1, true, 0, nullptr);
    FLOW_CHECK(!changed && requested == 60 &&
        flow.state == COFFEE_PUMP_FLOW_CALIBRATION_MISSING &&
        flow.reason == COFFEE_PUMP_FLOW_REASON_CALIBRATION_MISSING);
    flow = {};
    coffee_pump_flow_controller_begin_shot(&flow, &settings,
        36.0f, 30.0f, 60);
    changed = coffee_pump_flow_controller_observe(&flow, true, false, 60,
        false, 0U, 0U, 0U, 0U, false, false, 0U, 0U, 0U, 0,
        2100000ULL, &requested, 0U, true, 0, &model, 1, 2100000ULL,
        false);
    FLOW_CHECK(!changed && requested == 60 && !flow.ramp_complete);
    changed = coffee_pump_flow_controller_observe(&flow, true, false, 60,
        false, 0U, 0U, 0U, 0U, false, false, 0U, 0U, 0U, 0,
        2167000ULL, &requested, 0U, true, 0, &model, 2, 2167000ULL, false);
    /* The brew owner now samples this controller on its common 200 ms cycle;
     * the former nested rate gate no longer holds the previous pressure time. */
    FLOW_CHECK(!changed && requested == 60 && flow.last_control_us == 2167000ULL);
    changed = coffee_pump_flow_controller_observe(&flow, true, false, 60,
        false, 0U, 0U, 0U, 0U, false, false, 0U, 0U, 0U, 0,
        2180000ULL, &requested, 0U, true, 0, &model, 3, 2180000ULL,
        true, true, 60U, true, 2180000ULL);
    FLOW_CHECK(changed && requested == static_cast<uint8_t>(
        floorf(flow.target_drive_percent + 0.5f)) &&
        isfinite(flow.predicted_flow_g_s) && !flow.pressure_limited &&
        flow.last_control_us == 2180000ULL &&
        flow.state == COFFEE_PUMP_FLOW_TRACKING);

    const auto frozen_control_settings = flow.settings;
    flow.error.log_ratio = logf(1.2f);
    flow.error.received_us = 2180000ULL;
    changed = coffee_pump_flow_controller_observe(&flow, true, false, 60,
        true, 1000000ULL, 1, 1, 1, true, true, 1, 2, 2500000ULL, 144,
        2500000ULL, &requested, 1, true, 0, &model, 4, 2500000ULL,
        true, true, 60U);
    FLOW_CHECK(changed && flow.flow_error_percent == 20 &&
        requested == static_cast<uint8_t>(floorf(coffee_pump_flow_model_target_drive(
            &model, flow.target_g_s / 1.2f, 0.0f, settings.drive_exponent,
            settings.pressure_coefficient_per_bar) + 0.5f)));
    flow.error.log_ratio = logf(0.8f);
    (void)coffee_pump_flow_controller_observe(&flow, true, false, 60,
        true, 1000000ULL, 1, 1, 1, true, true, 1, 3, 2800000ULL, 96,
        2800000ULL, &requested, 1, true, 0, &model, 5, 2800000ULL,
        true, true, 60U);
    FLOW_CHECK(flow.flow_error_percent == -20 &&
        requested > coffee_pump_flow_model_target_drive(&model, flow.target_g_s,
            0.0f, settings.drive_exponent, settings.pressure_coefficient_per_bar) &&
        memcmp(&flow.settings, &frozen_control_settings, sizeof(flow.settings)) == 0);

    coffee_pump_flow_controller_t late_scale = {};
    coffee_pump_flow_controller_begin_shot(&late_scale, &settings,
        36.0f, 30.0f, 60U);
    changed = coffee_pump_flow_controller_observe(&late_scale, true, false,
        60U, false, 0U, 0U, 0U, 0U, false, false, 0U, 0U, 0U, 0,
        2100000ULL, &requested, 7U, true, 0, &model, 1U, 2100000ULL,
        false);
    FLOW_CHECK(!changed && !late_scale.epoch_invalidated &&
        late_scale.state == COFFEE_PUMP_FLOW_RAMPING);
    changed = coffee_pump_flow_controller_observe(&late_scale, true, false,
        60U, false, 0U, 0U, 0U, 0U, false, false, 0U, 0U, 0U, 0,
        2180000ULL, &requested, 7U, true, 0, &model, 2U, 2180000ULL,
        true, true, 60U, true, 2180000ULL);
    FLOW_CHECK(changed && late_scale.ramp_complete &&
        !late_scale.epoch_invalidated &&
        late_scale.last_control_us == 2180000ULL);
    changed = coffee_pump_flow_controller_observe(&late_scale, true, false,
        requested, false, 0U, 7U, 0U, 7U, true, true, 1U, 1U,
        2500000ULL, 30, 2500000ULL, &requested, 7U, true, 0, &model,
        3U, 2500000ULL, true, true, requested, true, 2180000ULL);
    FLOW_CHECK(!late_scale.epoch_invalidated && late_scale.observed_valid &&
        late_scale.last_sample_us == 2500000ULL &&
        late_scale.state == COFFEE_PUMP_FLOW_TRACKING);

    coffee_pump_flow_controller_t changed_epoch = {};
    coffee_pump_flow_controller_begin_shot(&changed_epoch, &settings,
        36.0f, 30.0f, 60U);
    uint8_t epoch_requested = 60U;
    changed = coffee_pump_flow_controller_observe(&changed_epoch, true, false,
        epoch_requested, true, 1000000ULL, 5U, 5U, 5U, true, true, 1U,
        1U, 2100000ULL, 30, 2100000ULL, &epoch_requested, 5U, true, 0,
        &model, 1U, 2100000ULL, true, true, epoch_requested, true,
        2100000ULL);
    FLOW_CHECK(changed_epoch.ramp_complete && !changed_epoch.epoch_invalidated &&
        changed_epoch.last_control_us == 2100000ULL);
    changed = coffee_pump_flow_controller_observe(&changed_epoch, true, false,
        epoch_requested, true, 1000000ULL, 6U, 5U, 6U, true, true, 2U,
        2U, 2400000ULL, 30, 2400000ULL, &epoch_requested, 5U, true, 0,
        &model, 2U, 2400000ULL, true, true, epoch_requested, true,
        2100000ULL);
    FLOW_CHECK(!changed_epoch.epoch_invalidated && changed_epoch.observed_valid &&
        changed_epoch.last_sample_generation == 2U && changed_epoch.last_control_us == 2400000ULL);

    coffee_pump_flow_controller_t changed_generation = {};
    coffee_pump_flow_controller_begin_shot(&changed_generation, &settings,
        36.0f, 30.0f, 60U);
    epoch_requested = 60U;
    (void)coffee_pump_flow_controller_observe(&changed_generation, true, false,
        epoch_requested, true, 1000000ULL, 5U, 5U, 5U, true, true, 1U,
        1U, 2100000ULL, 30, 2100000ULL, &epoch_requested, 5U, true, 0,
        &model, 1U, 2100000ULL, true, true, epoch_requested, true,
        2100000ULL);
    changed = coffee_pump_flow_controller_observe(&changed_generation, true,
        false, epoch_requested, true, 1000000ULL, 5U, 5U, 5U, true, true,
        2U, 2U, 2400000ULL, 30, 2400000ULL, &epoch_requested, 5U, true,
        0, &model, 2U, 2400000ULL, true, true, epoch_requested, true,
        2100000ULL);
    FLOW_CHECK(!changed_generation.epoch_invalidated && changed_generation.observed_valid &&
        changed_generation.last_sample_generation == 2U && changed_generation.last_control_us == 2400000ULL);

    changed = coffee_pump_flow_controller_observe(&flow, true, false, 38,
        true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 2100000ULL, 100,
        2300000ULL, &requested, 1, true, 8900, &model, 4, 2300000ULL, true);
    FLOW_CHECK(changed && requested < 38 && flow.pressure_limited &&
        flow.target_drive_percent < 38.0f &&
        flow.reason == COFFEE_PUMP_FLOW_REASON_PRESSURE_CEILING &&
        isnan(flow.predicted_flow_g_s));
    const uint8_t backed_off = requested;
    changed = coffee_pump_flow_controller_observe(&flow, true, false,
        backed_off, true, 1000000ULL, 1, 1, 1, true, true, 1, 1,
        2100000ULL, 100, 2367000ULL, &requested, 1, true, 8700, &model,
        4, 2367000ULL, true);
    FLOW_CHECK(!changed && flow.pressure_limited);
    changed = coffee_pump_flow_controller_observe(&flow, true, false,
        backed_off, true, 1000000ULL, 1, 1, 1, true, true, 1, 1,
        2100000ULL, 100, 2500000ULL, &requested, 1, true, 8700, &model,
        5, 2500000ULL, true);
    FLOW_CHECK(flow.pressure_limited && requested < backed_off);
    FLOW_CHECK(!coffee_pump_flow_controller_observe(&flow, true, false, requested,
        true, 1000000ULL, 1, 1, 1, true, true, 1, 2, 2800000ULL, 100,
        2800000ULL, &requested, 1, false, 0, &model, 8, 2800000ULL, true) &&
        flow.reason == COFFEE_PUMP_FLOW_REASON_PRESSURE_STALE);

    // Use the Pinoro crossing with a higher pending request to distinguish it from the ACK.
    coffee_pump_flow_settings_t recovery_settings = settings;
    recovery_settings.drive_exponent = 1.800155f;
    recovery_settings.pressure_coefficient_per_bar = 0.187882f;
    coffee_pump_flow_controller_t recovery = {};
    coffee_pump_flow_controller_begin_shot(&recovery, &recovery_settings,
        40.0f, 25.0f, 75);
    uint8_t recovery_drive = 75;
    uint64_t recovery_us = 2000000ULL;
    uint32_t recovery_sequence = 0;
    auto recovery_step = [&](int32_t pressure_mbar, uint8_t acknowledged) {
        recovery_us += 240000ULL;
        ++recovery_sequence;
        (void)coffee_pump_flow_controller_observe(&recovery, true, false,
            recovery_drive, true, 1000000ULL, 1, 1, 1, true, true,
            1, recovery_sequence, recovery_us, 100, recovery_us,
            &recovery_drive, 1, true, pressure_mbar, &measured_model,
            recovery_sequence, recovery_us, true, true, acknowledged);
    };
    recovery.error.log_ratio = logf(0.5f);
    recovery.error.received_us = recovery_us;
    recovery_step(9110, 69);
    for (unsigned i = 0; i < 8; ++i) recovery_step(9000, recovery_drive);
    FLOW_CHECK(recovery.pressure_limited && recovery_drive == 60);
    recovery_step(8455, recovery_drive);
    FLOW_CHECK(!recovery.pressure_limited && recovery_drive == 69);
    recovery.error.log_ratio = logf(0.95f);
    recovery_step(7058, recovery_drive);
    FLOW_CHECK(recovery_drive == 64);
    recovery_step(9110, recovery_drive);
    FLOW_CHECK(recovery.pressure_limited && recovery_drive < 64);
    recovery.error.log_ratio = logf(0.5f);
    recovery_step(8455, recovery_drive);
    FLOW_CHECK(recovery_drive == 69);
    coffee_pump_flow_controller_begin_shot(&recovery, &recovery_settings,
        75.0f, 25.0f, 75);
    FLOW_CHECK(recovery.error.received_us == 0 && recovery.error.log_ratio == 0.0f &&
        recovery.error.variance == 0.0f && recovery.flow_error_percent == 0);
    recovery_drive = 75;
    recovery_step(8455, recovery_drive);
    FLOW_CHECK(recovery_drive == 100);

    coffee_pump_flow_settings_t long_learned_delay = settings;
    long_learned_delay.delay_ms = 5000U;
    coffee_pump_flow_controller_t delay_alignment = {};
    coffee_pump_flow_controller_begin_shot(&delay_alignment,
        &long_learned_delay, 36.0f, 30.0f, 60);
    changed = coffee_pump_flow_controller_observe(&delay_alignment, true,
        false, 60, true, 1000000ULL, 1, 1, 1, true, true, 1, 1,
        1100000ULL, 100, 1200000ULL, &requested, 1, true, 0, &model,
        1, 1200000ULL, false);
    FLOW_CHECK(!changed && requested == 60 &&
        delay_alignment.state == COFFEE_PUMP_FLOW_RAMPING &&
        delay_alignment.delay_ms == 5000U);
    changed = coffee_pump_flow_controller_observe(&delay_alignment, true,
        false, requested, true, 1000000ULL, 1, 1, 1, true, true, 1, 1,
        1100000ULL, 100, 1267000ULL, &requested, 1, true, 0, &model,
        2, 1267000ULL, false);
    /* The common brew cycle owns the cadence; the fresh pressure identity is
     * no longer held behind the controller's former second rate gate. */
    FLOW_CHECK(!changed && delay_alignment.last_pressure_sequence == 2U &&
        delay_alignment.last_control_us == 1267000ULL);
    changed = coffee_pump_flow_controller_observe(&delay_alignment, true,
        false, requested, true, 1000000ULL, 1, 1, 1, true, true, 1, 1,
        1100000ULL, 100, 1400000ULL, &requested, 1, true, 0, &model,
        3, 1400000ULL, false);
    FLOW_CHECK(!changed && requested == 60 &&
        delay_alignment.delay_ms == 5000U);

    coffee_pump_flow_controller_t low_drive = {};
    coffee_pump_flow_settings_t pressure_settings = settings;
    coffee_pump_flow_controller_begin_shot(&low_drive, &pressure_settings,
        36.0f, 30.0f, 20);
    low_drive.last_control_us = 2000000ULL;
    const float plateau_cap = coffee_pump_flow_model_pressure_drive(
        &model, 8800.0f) - 1.0f;
    FLOW_CHECK(plateau_cap > 20.0f);
    changed = coffee_pump_flow_controller_observe(&low_drive, true, false,
        20, true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 2100000ULL, 100,
        2100000ULL, &requested, 1, true, 8900, &model, 1, 2100000ULL, true);
    FLOW_CHECK(changed && low_drive.pressure_limited && requested < 20 &&
        low_drive.target_drive_percent < 20.0f &&
        isnan(low_drive.predicted_flow_g_s) &&
        low_drive.last_control_us == 2100000ULL);

    coffee_pump_flow_controller_t ack_lag = {};
    coffee_pump_flow_settings_t ack_settings = state.flow_settings;
    coffee_pump_flow_controller_begin_shot(&ack_lag, &ack_settings,
        36.0f, 30.0f, 80);
    ack_lag.output_percent = 80.0f;
    requested = 80;
    changed = coffee_pump_flow_controller_observe(&ack_lag, true, false,
        80, true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 1100000ULL, 100,
        1200000ULL, &requested, 1, true, 9200, &model, 1, 1200000ULL, true,
        true, 20);
    FLOW_CHECK(changed && ack_lag.pressure_limited &&
        ack_lag.target_drive_percent < 20.0f && requested <= 20 &&
        ack_lag.output_percent < 20.0f);
    const float first_ack_lag_output = ack_lag.output_percent;
    changed = coffee_pump_flow_controller_observe(&ack_lag, true, false,
        20, true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 1100000ULL, 100,
        1267000ULL, &requested, 1, true, 9200, &model, 2, 1267000ULL, true,
        true, 20);
    FLOW_CHECK(changed && requested < 20 &&
        ack_lag.last_pressure_sequence == 2U &&
        ack_lag.last_control_us == 1267000ULL);
    changed = coffee_pump_flow_controller_observe(&ack_lag, true, false,
        20, true, 1000000ULL, 1, 1, 1, true, true, 1, 1, 1100000ULL, 100,
        1400000ULL, &requested, 1, true, 9200, &model, 3, 1400000ULL, true,
        true, 20);
    FLOW_CHECK(changed && requested < 20 && requested <= 20 &&
        ack_lag.output_percent < first_ack_lag_output);

    auto observe_qualified_flow = [&](coffee_pump_flow_controller_t *candidate,
        uint64_t sample_us, uint32_t sequence, int32_t flow_cg_s,
        bool flow_valid, uint64_t now_us) {
        uint8_t desired = 60U;
        (void)coffee_pump_flow_controller_observe(candidate, true, false,
            desired, false, 0U, 1U, 0U, 1U, true, flow_valid, 1U,
            sequence, sample_us, flow_cg_s, now_us, &desired, 0U, true,
            3000, &model, sequence, sample_us, true, true, desired, true,
            1000000ULL);
    };
    coffee_pump_flow_controller_t qualified = {};
    coffee_pump_flow_controller_begin_shot(&qualified, &settings,
        36.0f, 30.0f, 60U);
    observe_qualified_flow(&qualified, 1000000ULL, 1U, 30, true, 1000000ULL);
    FLOW_CHECK(!qualified.learning_qualified &&
        qualified.learning_flow_since_us == 1000000ULL);
    observe_qualified_flow(&qualified, 1250000ULL, 2U, 30, true, 1250000ULL);
    observe_qualified_flow(&qualified, 1500000ULL, 3U, 30, true, 1500000ULL);
    observe_qualified_flow(&qualified, 1750000ULL, 4U, 30, true, 1750000ULL);
    FLOW_CHECK(!qualified.learning_qualified);
    observe_qualified_flow(&qualified, 2000000ULL, 5U, 30, true, 2000000ULL);
    FLOW_CHECK(qualified.learning_qualified &&
        qualified.learning_qualified_us == 2000000ULL &&
        !coffee_pump_flow_controller_learning_prediction_allowed(
            &qualified, true, 1999999ULL) &&
        coffee_pump_flow_controller_learning_prediction_allowed(
            &qualified, true, 2000000ULL) &&
        !coffee_pump_flow_controller_learning_prediction_allowed(
            &qualified, false, 2000000ULL));

    coffee_pump_flow_controller_t reset_qualification = {};
    coffee_pump_flow_controller_begin_shot(&reset_qualification, &settings,
        36.0f, 30.0f, 60U);
    observe_qualified_flow(&reset_qualification, 1000000ULL, 1U, 30,
        true, 1000000ULL);
    observe_qualified_flow(&reset_qualification, 1250000ULL, 2U, 20,
        true, 1250000ULL);
    FLOW_CHECK(reset_qualification.learning_flow_since_us == 0U);
    observe_qualified_flow(&reset_qualification, 1500000ULL, 3U, 30,
        true, 1500000ULL);
    observe_qualified_flow(&reset_qualification, 1750000ULL, 4U, 30,
        false, 1750000ULL);
    FLOW_CHECK(reset_qualification.learning_flow_since_us == 0U);
    observe_qualified_flow(&reset_qualification, 2000000ULL, 5U, 30,
        true, 2000000ULL);
    observe_qualified_flow(&reset_qualification, 2500000ULL, 6U, 30,
        true, 2500000ULL);
    observe_qualified_flow(&reset_qualification, 2500000ULL, 6U, 30,
        true, 3100000ULL);
    FLOW_CHECK(reset_qualification.learning_flow_since_us == 0U);
    observe_qualified_flow(&reset_qualification, 3250000ULL, 7U, 30,
        true, 3250000ULL);
    observe_qualified_flow(&reset_qualification, 3500000ULL, 8U, 30,
        true, 3500000ULL);
    observe_qualified_flow(&reset_qualification, 3750000ULL, 9U, 30,
        true, 3750000ULL);
    observe_qualified_flow(&reset_qualification, 4000000ULL, 10U, 30,
        true, 4000000ULL);
    FLOW_CHECK(!reset_qualification.learning_qualified &&
        !coffee_pump_flow_controller_learning_prediction_allowed(
            &reset_qualification, true, 4250000ULL));
    observe_qualified_flow(&reset_qualification, 4250000ULL, 11U, 30,
        true, 4250000ULL);
    FLOW_CHECK(reset_qualification.learning_qualified &&
        reset_qualification.learning_qualified_us == 4250000ULL);

    coffee_pump_flow_learning_state_t gate_prior = {};
    coffee_pump_flow_learning_state_default(&settings, &gate_prior);
    coffee_pump_flow_learner_t gated_learner = {};
    coffee_pump_flow_learner_reset(&gated_learner, 1U, 1U, 1U,
        &gate_prior, &settings);
    const bool early_prediction_allowed =
        coffee_pump_flow_controller_learning_prediction_allowed(
            &reset_qualification, true, 4249999ULL);
    FLOW_CHECK(!early_prediction_allowed &&
        !coffee_pump_flow_learner_record_prediction(&gated_learner, 2.0f,
            3000, 4249999ULL, 1U, 1U, 1U, 1U, early_prediction_allowed,
            true, false) && gated_learner.history_count == 0U);
    FLOW_CHECK(coffee_pump_flow_learner_record_prediction(&gated_learner,
        2.0f, 3000, 4250000ULL, 2U, 1U, 1U, 1U,
        coffee_pump_flow_controller_learning_prediction_allowed(
            &reset_qualification, true, 4250000ULL), true, false) &&
        gated_learner.history_count == 1U);
    observe_qualified_flow(&reset_qualification, 4500000ULL, 12U, 0,
        true, 4500000ULL);
    FLOW_CHECK(reset_qualification.learning_qualified &&
        reset_qualification.learning_qualified_us == 4250000ULL);

    coffee_pump_flow_learner_t learner = {};
    settings = state.flow_settings;
    settings.delay_ms = 1500U;
    settings.delay_learning_rate = 1.0f;
    coffee_pump_flow_learning_state_t prior = {};
    coffee_pump_flow_learning_state_default(&settings, &prior);
    prior.mean_drive_exponent = 1.2f;
    prior.mean_pressure_coefficient_per_bar = 0.4f;
    coffee_pump_flow_learner_reset(&learner, 1, 1, 1, &prior, &settings);
    const float known_exponent = 1.9f;
    const float known_pressure = 0.12f;
    const uint16_t known_delay_ms = 1500U;
    const auto drive_at_us = [](uint64_t at_us) {
        const float seconds = static_cast<float>(at_us - 1000000ULL) /
            1000000.0f;
        return 62.0f + 20.0f * sinf(seconds * 0.37f) +
            9.0f * sinf(seconds * 0.91f + 0.3f);
    };
    const auto pressure_at_us = [](uint64_t at_us) {
        const float seconds = static_cast<float>(at_us - 1000000ULL) /
            1000000.0f;
        return 1850.0f + 620.0f * sinf(seconds * 0.23f + 0.7f) +
            280.0f * sinf(seconds * 0.61f + 0.1f);
    };
    uint32_t pressure_sequence = 0;
    uint32_t scale_sequence = 0;
    uint64_t next_scale_us = 1050000ULL;
    uint32_t offered_scale_samples = 0;
    for (uint64_t pressure_us = 1000000ULL; pressure_us <= 80000000ULL;
         pressure_us += 66667ULL) {
        const float pressure_mbar = pressure_at_us(pressure_us);
        const float free_flow = coffee_pump_flow_model_flow_at(&model,
            drive_at_us(pressure_us));
        (void)coffee_pump_flow_learner_record_prediction(&learner, free_flow,
            static_cast<int32_t>(pressure_mbar), pressure_us,
            ++pressure_sequence, 1, 1, 1, true, true, false);
        while (pressure_us >= next_scale_us) {
            const uint64_t source_us = next_scale_us -
                static_cast<uint64_t>(known_delay_ms) * 1000ULL;
            float source_flow = 0.0f;
            float source_pressure = 0.0f;
            if (coffee_pump_flow_history_at(&learner, source_us,
                    &source_flow, &source_pressure)) {
                const float observed = 10.0f *
                    powf(source_flow / 10.0f, known_exponent) *
                    expf(-known_pressure * source_pressure / 1000.0f);
                ++offered_scale_samples;
                (void)coffee_pump_flow_learner_update(&learner, &settings,
                    observed, next_scale_us, 6000000ULL, 9500, 10.0f,
                    1, 1, 1, ++scale_sequence, true, false);
            }
            next_scale_us += 100000ULL;
        }
    }
    // Collect sufficient statistics, keeping every active coefficient fixed.
    FLOW_CHECK(learner.candidate.mean_drive_exponent == prior.mean_drive_exponent &&
        learner.candidate.mean_pressure_coefficient_per_bar == prior.mean_pressure_coefficient_per_bar &&
        learner.candidate.covariance_nn == prior.covariance_nn &&
        learner.shot_fit.observations > 20U &&
        learner.shot_fit.observations * 3U < offered_scale_samples);
    const float *moments = learner.shot_fit.moments[known_delay_ms / 250U];
    FLOW_CHECK(fabsf(moments[2] - known_exponent * moments[0] -
        known_pressure * moments[1]) < 0.001f &&
        fabsf(moments[4] - known_pressure * moments[3]) < 0.002f);
    coffee_pump_flow_learning_state_t promoted = {};
    FLOW_CHECK(coffee_pump_flow_learner_promote(&learner, &settings,
        &promoted) && promoted.completed_shots == 1U &&
        promoted.covariance_nn == prior.covariance_nn &&
        promoted.delay_ms == prior.delay_ms);

    coffee_pump_flow_learner_t masked = {};
    settings.delay_ms = 1000U;
    coffee_pump_flow_learning_state_t masked_prior = {};
    coffee_pump_flow_learning_state_default(&settings, &masked_prior);
    coffee_pump_flow_learner_reset(&masked, 2, 1, 1, &masked_prior,
                                   &settings);
    uint32_t mask_pressure_sequence = 0;
    const auto record_mask_sample = [&](uint64_t at_us, int32_t pressure,
                                        bool excluded) {
        (void)coffee_pump_flow_learner_record_prediction(&masked, 5.0f,
            pressure, at_us, ++mask_pressure_sequence, 2, 1, 1, true,
            true, excluded);
    };
    record_mask_sample(1000000ULL, 1000, false);
    record_mask_sample(1066667ULL, 1000, false);
    record_mask_sample(1133334ULL, 10700, true);
    const uint8_t feature_count_after_pulse = masked.history_count;
    const uint8_t pressure_count_after_pulse = masked.pressure_history_count;
    FLOW_CHECK(feature_count_after_pulse == 1U &&
               pressure_count_after_pulse == 3U);
    record_mask_sample(1133334ULL, 10700, true);
    FLOW_CHECK(masked.history_count == feature_count_after_pulse &&
               masked.pressure_history_count == pressure_count_after_pulse);
    record_mask_sample(1200001ULL, 1000, false);
    record_mask_sample(1266668ULL, 1000, false);
    float masked_flow = 0.0f;
    float masked_pressure = 0.0f;
    FLOW_CHECK(!coffee_pump_flow_history_at(&masked, 1150000ULL,
        &masked_flow, &masked_pressure));
    FLOW_CHECK(!coffee_pump_flow_pressure_window_clear(&masked,
        1100000ULL, 1150000ULL, 10693));

    coffee_pump_flow_learner_t bracketed = {};
    uint32_t bracket_sequence = 0;
    (void)coffee_pump_flow_learner_record_prediction(&bracketed, 5.0f, 10600,
        2000000ULL, ++bracket_sequence, 3, 1, 1, true, true, false);
    (void)coffee_pump_flow_learner_record_prediction(&bracketed, 5.0f, 10800,
        2066667ULL, ++bracket_sequence, 3, 1, 1, true, true, true);
    (void)coffee_pump_flow_learner_record_prediction(&bracketed, 5.0f, 10500,
        2133334ULL, ++bracket_sequence, 3, 1, 1, true, true, false);
    FLOW_CHECK(!coffee_pump_flow_pressure_window_clear(&bracketed,
        2040000ULL, 2050000ULL, 10693));

    coffee_pump_flow_learner_t configured_limit_bracket = {};
    uint32_t configured_limit_sequence = 0;
    (void)coffee_pump_flow_learner_record_prediction(
        &configured_limit_bracket, 5.0f, 9000, 1000000ULL,
        ++configured_limit_sequence, 4, 1, 1, true, true, false);
    (void)coffee_pump_flow_learner_record_prediction(
        &configured_limit_bracket, 5.0f, 8500, 1100000ULL,
        ++configured_limit_sequence, 4, 1, 1, true, true, false);
    (void)coffee_pump_flow_learner_record_prediction(
        &configured_limit_bracket, 5.0f, 8500, 1200000ULL,
        ++configured_limit_sequence, 4, 1, 1, true, true, false);
    FLOW_CHECK(coffee_pump_flow_pressure_window_clear(
        &configured_limit_bracket, 1050000ULL, 1200000ULL, 10693));

    uint32_t mask_scale_sequence = 0U;
    for (uint64_t pressure_us = 1333335ULL; pressure_us <= 6600000ULL;
         pressure_us += 66667ULL)
        record_mask_sample(pressure_us, 1000, false);
    record_mask_sample(6600028ULL, 1000, false);
    (void)coffee_pump_flow_learner_update(&masked, &settings, 1.0f,
        6600000ULL, 1000000ULL, 10693, 10.0f, 2, 1, 1,
        ++mask_scale_sequence, true, false);
    FLOW_CHECK(masked.candidate.independent_observations == 0U);

    uint64_t next_mask_scale_us = 6700000ULL;
    uint64_t last_mask_scale_us = 6600000ULL;
    for (uint64_t pressure_us = 6666695ULL; pressure_us <= 14000000ULL;
         pressure_us += 66667ULL) {
        const bool configured_pressure_limited =
            pressure_us >= 8000000ULL && pressure_us < 8060000ULL;
        record_mask_sample(pressure_us,
            configured_pressure_limited ? 9000 : 1000,
            false);
        while (pressure_us >= next_mask_scale_us) {
            (void)coffee_pump_flow_learner_update(&masked, &settings, 1.0f,
                next_mask_scale_us, 1000000ULL, 10693, 10.0f, 2, 1, 1,
                ++mask_scale_sequence, true, false);
            last_mask_scale_us = next_mask_scale_us;
            next_mask_scale_us += 100000ULL;
        }
    }
    FLOW_CHECK(coffee_pump_flow_pressure_window_clear(&masked,
        8000000ULL, 8500000ULL, 10693));
    FLOW_CHECK(coffee_pump_flow_pressure_window_clear(&masked,
        13000000ULL, 13500000ULL, 10693));
    FLOW_CHECK(coffee_pump_flow_history_at(&masked, 13200000ULL,
        &masked_flow, &masked_pressure));

    FLOW_CHECK(masked.candidate.independent_observations > 0U &&
               masked.candidate.delay_observations == masked.shot_fit.observations);
    const uint32_t learned_before_noise =
        masked.candidate.independent_observations;
    const uint8_t history_before_noise = masked.history_count;
    (void)coffee_pump_flow_learner_update(&masked, &settings, 0.04f,
        last_mask_scale_us + 100000ULL, 1000000ULL, 10693, 10.0f, 2, 1, 1,
        ++mask_scale_sequence, true, false);
    FLOW_CHECK(masked.valid && masked.history_count == history_before_noise &&
               masked.candidate.independent_observations == learned_before_noise);

    coffee_pump_flow_learner_reset(&masked, 2, 1, 1, &masked_prior,
                                   &settings);
    pressure_sequence = 0;
    scale_sequence = 0;
    next_scale_us = 1050000ULL;
    for (uint64_t pressure_us = 1000000ULL; pressure_us <= 30000000ULL;
         pressure_us += 66667ULL) {
        const float free_flow = 5.0f;
        (void)coffee_pump_flow_learner_record_prediction(&masked, free_flow,
            2000, pressure_us, ++pressure_sequence, 2, 1, 1, true, true,
            false);
        while (pressure_us >= next_scale_us) {
            const float observed = 10.0f * powf(0.5f, 1.7f) * expf(-0.14f * 2.0f);
            (void)coffee_pump_flow_learner_update(&masked, &settings, observed,
                next_scale_us, 1000000ULL, 10693, 10.0f, 2, 1, 1,
                ++scale_sequence, true, false);
            next_scale_us += 100000ULL;
        }
    }
    FLOW_CHECK(masked.candidate.independent_observations > 0U &&
               masked.candidate.delay_observations == masked.shot_fit.observations);
    const coffee_pump_flow_learning_state_t retained_candidate = masked.candidate;
    const coffee_pump_flow_shot_fit_t retained_fit = masked.shot_fit;
    const uint8_t retained_updated = masked.updated_this_shot;
    coffee_pump_flow_learner_clear_history(&masked, 3, 4, 5);
    FLOW_CHECK(memcmp(&masked.candidate, &retained_candidate,
                      sizeof(retained_candidate)) == 0 &&
               memcmp(&masked.shot_fit, &retained_fit, sizeof(retained_fit)) == 0 &&
               masked.updated_this_shot == retained_updated &&
               masked.valid && masked.settings_revision == 3 &&
               masked.scale_generation == 4 && masked.scale_epoch == 5 &&
               masked.history_count == 0 && masked.history_next == 0 &&
               masked.pressure_history_count == 0 &&
               masked.pressure_history_next == 0 &&
               masked.last_history_us == 0 && masked.last_pressure_event_us == 0 &&
               masked.last_observation_us == 0 &&
               masked.last_learning_update_us == 0 &&
               masked.last_scale_sequence == 0 && masked.last_pressure_sequence == 0);
    float cleared_flow = 0.0f, cleared_pressure = 0.0f;
    FLOW_CHECK(!coffee_pump_flow_history_at(&masked, 30000000ULL,
                   &cleared_flow, &cleared_pressure) &&
               !coffee_pump_flow_pressure_at(&masked, 30000000ULL,
                   &cleared_pressure));
    return true;
}
#undef FLOW_CHECK

static int test_flow_enable_preserves_manual_base_and_priority(void) {
    coffee_pump_strength_state_t before_enable = {};
    coffee_pump_strength_init(&before_enable);
    coffee_pump_strength_worker_available(&before_enable, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&before_enable, "espresso", 1, 75));
    coffee_pump_strength_startup_calibration_update(&before_enable,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    CHECK(coffee_pump_strength_override(&before_enable, 40, nullptr,
        before_enable.idle_generation));
    CHECK(coffee_pump_strength_flow_configure(&before_enable, true, 1000, 0));
    CHECK(before_enable.flow_enabled && before_enable.flow_revision == 1 &&
          before_enable.idle_request_valid &&
          before_enable.desired_percent == 40 &&
          before_enable.idle_apply_pending &&
          !before_enable.flow.manual_suspended);
    CHECK(coffee_pump_strength_begin_shot(&before_enable, "flow-recipe-shot",
        "espresso", 1, 75, 36.0f, 30.0f));
    CHECK(before_enable.shot_active && before_enable.flow_enabled &&
          !before_enable.active_override && before_enable.desired_percent == 40 &&
          before_enable.flow.base_percent == 40.0f &&
          before_enable.flow.output_percent == 40.0f &&
          !before_enable.flow.manual_suspended &&
          before_enable.flow.state == COFFEE_PUMP_FLOW_WAITING_FOR_ONSET);

    coffee_pump_strength_state_t after_enable = {};
    coffee_pump_strength_init(&after_enable);
    coffee_pump_strength_worker_available(&after_enable, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&after_enable, "espresso", 1, 75));
    coffee_pump_strength_startup_calibration_update(&after_enable,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    CHECK(coffee_pump_strength_flow_configure(&after_enable, true, 1000, 0));
    CHECK(coffee_pump_strength_override(&after_enable, 40, nullptr,
        after_enable.idle_generation));
    CHECK(coffee_pump_strength_flow_configure(&after_enable, true, 1500,
        after_enable.flow_revision) && after_enable.idle_request_valid &&
        after_enable.desired_percent == 40);
    CHECK(coffee_pump_strength_flow_configure(&after_enable, false, 1500,
        after_enable.flow_revision) && !after_enable.flow_enabled &&
        after_enable.idle_request_valid && after_enable.desired_percent == 40);
    CHECK(coffee_pump_strength_begin_shot(&after_enable, "manual-next-shot",
        "espresso", 1, 75, 36.0f, 30.0f));
    CHECK(after_enable.active_override &&
          after_enable.active_override_percent == 40 &&
          after_enable.desired_percent == 40);
    CHECK(coffee_pump_strength_flow_configure(&after_enable, true, 1500,
        after_enable.flow_revision) && after_enable.active_override &&
        after_enable.desired_percent == 40 &&
        after_enable.flow.state == COFFEE_PUMP_FLOW_NEXT_SHOT);

    coffee_pump_strength_state_t uncertain = {};
    coffee_pump_strength_init(&uncertain);
    coffee_pump_strength_worker_available(&uncertain, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&uncertain, "espresso", 1, 75));
    coffee_pump_strength_startup_calibration_update(&uncertain,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    CHECK(coffee_pump_strength_override(&uncertain, 40, nullptr,
        uncertain.idle_generation));
    coffee_pump_strength_failure(&uncertain, "set_no_ack");
    CHECK(coffee_pump_strength_flow_configure(&uncertain, true, 1000, 0) &&
          uncertain.idle_request_valid && uncertain.desired_percent == 40 &&
          uncertain.idle_apply_pending && uncertain.set_ack_uncertain &&
          uncertain.recovery_pending &&
          strcmp(uncertain.error, "set_no_ack") == 0);
    uint8_t target = 0;
    bool shot_active = false;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(coffee_pump_strength_target_snapshot(&uncertain, &target,
        &shot_active, shot_id) && target == 40 && uncertain.recovery_pending &&
          uncertain.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(uncertain.error, "set_no_ack") == 0);
    return 0;
}

static int test_brew_flush_temporary_target_restores_and_fences_owners(void) {
    coffee_pump_strength_state_t state = {};
    coffee_pump_strength_init(&state);
    coffee_pump_strength_worker_available(&state, true, nullptr);
    state.desired_valid = 1U;
    state.desired_percent = 67U;
    state.acknowledged_valid = 1U;
    state.acknowledged_percent = 67U;
    const uint32_t before_generation = state.desired_generation;
    CHECK(coffee_pump_strength_brew_flush_set(&state, true));
    CHECK(state.brew_flush_override &&
          state.desired_valid && state.desired_percent == 100U &&
          state.desired_generation != before_generation);
    uint8_t target = 0;
    bool shot_active = false;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(coffee_pump_strength_target_snapshot(&state, &target,
        &shot_active, shot_id) && target == 100U && !shot_active);
    CHECK(!coffee_pump_strength_override(&state, 50U, nullptr,
        state.idle_generation));
    CHECK(!coffee_pump_strength_reset(&state, nullptr,
        state.idle_generation));
    CHECK(!coffee_pump_strength_interface_request(&state,
        COFFEE_PUMP_INTERFACE_I2C, state.idle_generation));
    CHECK(coffee_pump_strength_record_set_ack(&state, 100U));
    CHECK(!coffee_pump_strength_target_snapshot(&state, &target,
        &shot_active, shot_id));

    const uint32_t flush_generation = state.desired_generation;
    CHECK(coffee_pump_strength_brew_flush_set(&state, false));
    CHECK(!state.brew_flush_override && state.desired_valid &&
          state.desired_percent == 67U && state.idle_apply_pending &&
          state.desired_generation != flush_generation);
    CHECK(coffee_pump_strength_target_snapshot(&state, &target,
        &shot_active, shot_id) && target == 67U && !shot_active);
    CHECK(coffee_pump_strength_record_set_ack(&state, 67U));
    CHECK(!coffee_pump_strength_target_snapshot(&state, &target,
        &shot_active, shot_id));

    coffee_pump_strength_state_t manual = {};
    coffee_pump_strength_init(&manual);
    coffee_pump_strength_worker_available(&manual, true, nullptr);
    manual.desired_valid = 1U;
    manual.desired_percent = 54U;
    manual.idle_request_valid = 1U;
    CHECK(!coffee_pump_strength_brew_flush_set(&manual, true) &&
          !manual.brew_flush_override && manual.desired_percent == 54U &&
          manual.idle_request_valid);

    CHECK(coffee_pump_strength_brew_flush_set(&state, true));
    CHECK(coffee_pump_strength_update_steam_mode(&state, true));
    CHECK(coffee_pump_strength_brew_flush_set(&state, false) &&
          state.desired_percent == 100U);
    CHECK(!coffee_pump_strength_brew_flush_set(&state, true));

    coffee_pump_strength_state_t shot = {};
    coffee_pump_strength_init(&shot);
    CHECK(coffee_pump_strength_begin_shot(&shot, "espresso-shot",
        "espresso", 1, 72));
    CHECK(!coffee_pump_strength_update_steam_mode(&shot, true) &&
          shot.desired_percent == 72U);
    CHECK(coffee_pump_strength_end_shot(&shot, "espresso-shot", 72U) &&
          shot.desired_percent == 100U && shot.idle_apply_pending);
    return 0;
}

static int test_idle_pump_set_and_recipe_handoff(void) {
    coffee_pump_strength_state_t uncalibrated_state = {};
    coffee_pump_strength_init(&uncalibrated_state);
    coffee_pump_strength_worker_available(&uncalibrated_state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&uncalibrated_state,
        "espresso", 1, 73));
    CHECK(uncalibrated_state.desired_percent ==
              COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT &&
          !uncalibrated_state.idle_apply_pending);
    coffee_pump_link_status_t boot_link = {};
    CHECK(coffee_pump_link_uart_level(&boot_link, 0) &&
          !uncalibrated_state.startup_calibration_valid);
    const uint32_t boot_idle_generation = uncalibrated_state.idle_generation;
    const uint32_t boot_desired_generation = uncalibrated_state.desired_generation;
    CHECK(!coffee_pump_strength_override(&uncalibrated_state, 40, nullptr,
                                        boot_idle_generation) &&
          !coffee_pump_strength_reset(&uncalibrated_state, nullptr,
                                      boot_idle_generation) &&
          uncalibrated_state.idle_generation == boot_idle_generation &&
          uncalibrated_state.desired_generation == boot_desired_generation &&
          !uncalibrated_state.idle_request_valid &&
          !uncalibrated_state.idle_apply_pending &&
          !uncalibrated_state.pending_override);
    uint8_t boot_target = 0;
    bool boot_shot_active = false;
    char boot_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(!coffee_pump_strength_target_snapshot(&uncalibrated_state,
        &boot_target, &boot_shot_active, boot_shot_id));
    coffee_brew_input_t boot_idle_input = {};
    boot_idle_input.last_gicar_rx_us = 1100000U;
    boot_idle_input.last_lcc_rx_us = 1100000U;
    boot_idle_input.original_lcc_rx_us = 1100000U;
    boot_idle_input.brew_button_rx_us = 1100000U;
    boot_idle_input.steam_button_rx_us = 1100000U;
    boot_idle_input.hot_water_button_rx_us = 1100000U;
    boot_idle_input.gicar_known = 1;
    boot_idle_input.lcc_known = 1;
    boot_idle_input.original_lcc_known = 1;
    boot_idle_input.steam_mode_known = 1;
    boot_idle_input.timer_state = 2;
    CHECK(coffee_brew_startup_prime_safe(&boot_idle_input, 1200000U,
        false, uncalibrated_state.idle_request_valid ||
            uncalibrated_state.idle_apply_pending,
        uncalibrated_state.active_override, uncalibrated_state.reset_once));

    coffee_pump_strength_state_t idle_state = {};
    coffee_pump_strength_init(&idle_state);
    coffee_pump_strength_worker_available(&idle_state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&idle_state, "espresso", 1, 73));
    coffee_pump_strength_startup_calibration_update(&idle_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 50, true, 0, nullptr);
    coffee_pump_link_status_t idle_link = {};
    CHECK(coffee_pump_link_uart_level(&idle_link, 0));
    CHECK(idle_state.desired_percent == 100 && idle_state.idle_apply_pending);

    FakeUart startup_default = {};
    startup_default.state = &idle_state;
    startup_default.link = &idle_link;
    CHECK(coffee_pump_strength_apply_target(startup_default) ==
          COFFEE_PUMP_TRANSACTION_APPLIED);
    const uint8_t set_ack_only[] = {'S', 'A'};
    CHECK(startup_default.event_count == sizeof(set_ack_only) &&
          memcmp(startup_default.events, set_ack_only,
                 sizeof(set_ack_only)) == 0 &&
          startup_default.frequency_reads == 0 &&
          startup_default.level_reads == 0 &&
          idle_state.acknowledged_valid &&
          idle_state.acknowledged_percent == 100 &&
          idle_link.dimmer_level_valid &&
          idle_link.dimmer_level_percent == 0 &&
          !idle_state.idle_apply_pending);

    const uint32_t default_generation = idle_state.desired_generation;
    CHECK(coffee_pump_strength_select_recipe(&idle_state, "lungo", 2, 58));
    CHECK(idle_state.selected_percent == 58 && idle_state.desired_percent == 100 &&
          idle_state.desired_generation == default_generation &&
          !idle_state.idle_apply_pending);
    uint8_t idle_target = 0;
    bool shot_active = false;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(!coffee_pump_strength_target_snapshot(&idle_state, &idle_target,
        &shot_active, shot_id));

    const uint32_t idle_scope = idle_state.idle_generation;
    CHECK(coffee_pump_strength_override(&idle_state, 50, nullptr, idle_scope));
    CHECK(idle_state.idle_request_valid && idle_state.idle_apply_pending &&
          !idle_state.pending_override && idle_state.desired_percent == 50 &&
          !coffee_pump_strength_override(&idle_state, 55, nullptr, idle_scope));
    CHECK(coffee_pump_strength_target_snapshot(&idle_state, &idle_target,
        &shot_active, shot_id) && idle_target == 50 && !shot_active);

    FakeUart idle_apply = {};
    idle_apply.state = &idle_state;
    idle_apply.link = &idle_link;
    CHECK(coffee_pump_strength_apply_target(idle_apply) ==
        COFFEE_PUMP_TRANSACTION_APPLIED);
    CHECK(idle_apply.event_count == sizeof(set_ack_only) &&
          memcmp(idle_apply.events, set_ack_only, sizeof(set_ack_only)) == 0 &&
          idle_apply.frequency_reads == 0 && idle_apply.level_reads == 0 &&
          idle_state.startup_calibration_valid &&
          idle_state.idle_request_valid && !idle_state.idle_apply_pending &&
          !idle_state.pending_override && idle_state.desired_percent == 50 &&
          idle_state.readiness == COFFEE_PUMP_STRENGTH_READY &&
          idle_state.acknowledged_valid &&
          idle_state.acknowledged_percent == 50 &&
          idle_link.dimmer_level_valid && idle_link.dimmer_level_percent == 0);

    const uint32_t recipe_scope = idle_state.idle_generation;
    CHECK(coffee_pump_strength_reset(&idle_state, nullptr, recipe_scope) &&
          !idle_state.idle_request_valid && idle_state.idle_apply_pending &&
          idle_state.desired_percent == 100 && !idle_state.pending_override);
    FakeUart reset_idle = {};
    reset_idle.state = &idle_state;
    reset_idle.link = &idle_link;
    CHECK(coffee_pump_strength_apply_target(reset_idle) ==
        COFFEE_PUMP_TRANSACTION_APPLIED);
    CHECK(!idle_state.idle_apply_pending && !idle_state.idle_request_valid &&
          idle_state.desired_percent == 100 &&
          idle_state.acknowledged_percent == 100 &&
          idle_link.dimmer_level_valid && idle_link.dimmer_level_percent == 0);

    coffee_pump_strength_state_t race_state = {};
    coffee_pump_strength_init(&race_state);
    coffee_pump_strength_worker_available(&race_state, true, nullptr);
    CHECK(coffee_pump_strength_flow_configure(&race_state, false, 1000, 0));
    CHECK(coffee_pump_strength_select_recipe(&race_state, "espresso", 1, 72));
    coffee_pump_strength_startup_calibration_update(&race_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    coffee_pump_link_status_t race_link = {};
    CHECK(coffee_pump_link_uart_level(&race_link, 10));
    CHECK(coffee_pump_strength_override(&race_state, 50, nullptr,
        race_state.idle_generation));
    const uint32_t stale_idle_generation = race_state.desired_generation;
    FakeUart idle_race = {};
    idle_race.state = &race_state;
    idle_race.link = &race_link;
    idle_race.begin_shot_after_set = true;
    CHECK(coffee_pump_strength_apply_target(idle_race) ==
        COFFEE_PUMP_TRANSACTION_APPLIED);
    CHECK(race_state.shot_active &&
          strcmp(race_state.shot_id, "idle-race-shot") == 0 &&
          race_state.active_override &&
          race_state.active_override_percent == 50 &&
          !race_state.idle_request_valid &&
          !race_state.idle_apply_pending && race_state.desired_percent == 50 &&
          race_state.desired_generation != stale_idle_generation &&
          idle_race.event_count == 2 && idle_race.events[0] == 'S' &&
          idle_race.events[1] == 'A' && race_state.acknowledged_valid &&
          race_state.acknowledged_percent == 50);
    FakeUart shot_recipe_apply = {};
    shot_recipe_apply.state = &race_state;
    shot_recipe_apply.link = &race_link;
    CHECK(coffee_pump_strength_apply_target(shot_recipe_apply) ==
        COFFEE_PUMP_TRANSACTION_STALE);
    CHECK(shot_recipe_apply.event_count == 0 &&
          race_state.desired_percent == 50 &&
          race_state.acknowledged_percent == 50 &&
          race_link.dimmer_level_valid && race_link.dimmer_level_percent == 10 &&
          race_state.startup_calibration_valid);
    CHECK(coffee_pump_strength_end_shot(&race_state, "idle-race-shot") &&
          race_state.calibration_ready && race_state.frequency_valid &&
          race_state.frequency_hz == 49 && !race_state.reset_once &&
          race_state.idle_apply_pending && race_state.desired_percent == 100);
    FakeUart after_shot_idle_apply = {};
    after_shot_idle_apply.state = &race_state;
    after_shot_idle_apply.link = &race_link;
    CHECK(coffee_pump_strength_apply_target(after_shot_idle_apply) ==
          COFFEE_PUMP_TRANSACTION_APPLIED);
    CHECK(after_shot_idle_apply.event_count == sizeof(set_ack_only) &&
          memcmp(after_shot_idle_apply.events, set_ack_only,
                 sizeof(set_ack_only)) == 0 &&
          race_state.startup_calibration_valid && race_state.frequency_hz == 49 &&
          race_state.desired_percent == 100 && !race_state.idle_apply_pending &&
          race_state.acknowledged_percent == 100 &&
          race_link.dimmer_level_valid && race_link.dimmer_level_percent == 10);

    coffee_pump_strength_state_t failed_state = {};
    coffee_pump_strength_init(&failed_state);
    coffee_pump_strength_worker_available(&failed_state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&failed_state, "espresso", 1, 73));
    coffee_pump_strength_startup_calibration_update(&failed_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    failed_state.acknowledged_valid = 1;
    failed_state.acknowledged_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
    failed_state.idle_apply_pending = 1;
    coffee_pump_link_status_t failed_link = {};
    CHECK(coffee_pump_link_uart_level(&failed_link, 0));
    FakeUart failed_apply = {};
    failed_apply.state = &failed_state;
    failed_apply.link = &failed_link;
    failed_apply.fake_time_us = 1000000U;
    failed_apply.set_ack = false;
    CHECK(coffee_pump_strength_apply_target(failed_apply) ==
        COFFEE_PUMP_TRANSACTION_SET_NO_ACK);
    coffee_pump_strength_failure(&failed_state, "set_no_ack");
    coffee_pump_strength_retry_state_t retry = {};
    coffee_pump_strength_retry_failed(&retry, failed_apply.fake_time_us);
    CHECK(failed_state.idle_apply_pending && failed_state.startup_calibration_valid &&
          failed_state.set_ack_uncertain && failed_state.recovery_pending &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0 &&
          failed_link.dimmer_level_valid && failed_link.dimmer_level_percent == 0);
    const size_t writes_after_timeout = failed_apply.set_writes;
    CHECK(failed_apply.latest_target(&idle_target) && idle_target == 100 &&
          failed_state.acknowledged_percent == failed_state.desired_percent &&
          failed_state.set_ack_uncertain);

    const uint64_t retry_deadline = retry.next_retry_at_us;
    CHECK(retry_deadline == failed_apply.fake_time_us + 10000U);
    CHECK(coffee_pump_strength_flow_configure(&failed_state, true, 0,
        failed_state.flow_revision));
    CHECK(coffee_pump_strength_begin_shot(&failed_state, "latched-shot",
        "espresso", 1, 73, 40.0f, 30.0f));
    CHECK(failed_state.set_ack_uncertain && failed_state.recovery_pending &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0);
    CHECK(coffee_pump_strength_reset(&failed_state, "latched-shot", 0) &&
          failed_state.set_ack_uncertain && failed_state.reset_once &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0 &&
          retry.next_retry_at_us == retry_deadline);
    failed_apply.fake_time_us = retry_deadline;
    CHECK(coffee_pump_strength_retry_wait_remaining_us(&retry,
              failed_apply.fake_time_us) == 0 &&
          coffee_pump_strength_apply_target(failed_apply) ==
              COFFEE_PUMP_TRANSACTION_SET_NO_ACK &&
          failed_apply.last_set_value == 73);
    coffee_pump_strength_failure(&failed_state, "set_no_ack");
    coffee_pump_strength_retry_failed(&retry, failed_apply.fake_time_us);
    CHECK(retry.consecutive_failures == 2 &&
          retry.next_retry_at_us == failed_apply.fake_time_us + 20000U &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0);
    for (uint32_t sample = 0; sample < 15; ++sample) {
        const uint64_t at_us = 1100000U + sample * 100000U;
        (void)coffee_pump_strength_flow_observe(&failed_state, true, 1000000U,
            1, 1, 1, true, true, 1, sample + 1, at_us, 400, at_us, 1);
    }
    CHECK(failed_state.desired_percent == 73 &&
          failed_state.flow.state == COFFEE_PUMP_FLOW_CALIBRATION_MISSING &&
          failed_state.flow.reason ==
              COFFEE_PUMP_FLOW_REASON_CALIBRATION_MISSING &&
          failed_state.set_ack_uncertain && failed_state.recovery_pending &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0);
    const uint8_t flow_target = failed_state.desired_percent;
    failed_apply.fake_time_us = retry.next_retry_at_us;
    CHECK(coffee_pump_strength_apply_target(failed_apply) ==
              COFFEE_PUMP_TRANSACTION_SET_NO_ACK &&
          failed_apply.last_set_value == flow_target);
    coffee_pump_strength_failure(&failed_state, "set_no_ack");
    coffee_pump_strength_retry_failed(&retry, failed_apply.fake_time_us);
    CHECK(retry.consecutive_failures == 3 &&
          retry.next_retry_at_us == failed_apply.fake_time_us + 40000U &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0);
    CHECK(coffee_pump_strength_end_shot(&failed_state, "latched-shot") &&
          failed_state.desired_percent == 100 &&
          failed_state.idle_apply_pending && failed_state.set_ack_uncertain &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0);
    CHECK(coffee_pump_strength_begin_shot(&failed_state, "recovery-next-shot",
        "espresso", 1, 61, 40.0f, 30.0f) &&
          failed_state.set_ack_uncertain && failed_state.recovery_pending &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(failed_state.error, "set_no_ack") == 0 &&
          failed_state.desired_percent == 61);
    const uint64_t next_retry_deadline = retry.next_retry_at_us;
    for (uint64_t notification_time = next_retry_deadline - 200000U;
         notification_time < next_retry_deadline;
         notification_time += 50000U) {
        CHECK(coffee_pump_strength_retry_wait_remaining_us(&retry,
                  notification_time) == next_retry_deadline - notification_time &&
              failed_apply.set_writes == writes_after_timeout + 2 &&
              retry.next_retry_at_us == next_retry_deadline);
    }
    failed_apply.fake_time_us = next_retry_deadline;
    failed_apply.set_ack = true;
    CHECK(coffee_pump_strength_retry_wait_remaining_us(&retry,
              failed_apply.fake_time_us) == 0);
    CHECK(coffee_pump_strength_apply_target(failed_apply) ==
          COFFEE_PUMP_TRANSACTION_APPLIED &&
          failed_apply.last_set_value == 61 &&
          failed_apply.last_acknowledged_value == 61 &&
          !failed_state.set_ack_uncertain && !failed_state.recovery_pending &&
          failed_state.readiness == COFFEE_PUMP_STRENGTH_READY &&
          failed_state.error[0] == '\0');
    coffee_pump_strength_retry_succeeded(&retry);
    CHECK(retry.consecutive_failures == 0 && retry.next_retry_at_us == 0 &&
          !coffee_pump_strength_target_snapshot(&failed_state, &idle_target,
              &shot_active, shot_id));
    CHECK(coffee_pump_strength_apply_target(failed_apply) ==
              COFFEE_PUMP_TRANSACTION_STALE &&
          failed_apply.set_writes == writes_after_timeout + 3 &&
          failed_apply.frequency_reads == 0 && failed_apply.level_reads == 0 &&
          failed_apply.event_count == 5 &&
          memcmp(failed_apply.events, "SSSSA", 5) == 0 &&
          failed_apply.command_gaps_valid());

    coffee_pump_strength_state_t flow_state = {};
    coffee_pump_strength_init(&flow_state);
    coffee_pump_strength_worker_available(&flow_state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&flow_state, "espresso", 1, 75));
    CHECK(coffee_pump_strength_flow_configure(&flow_state, true, 0, 0));
    CHECK(coffee_pump_strength_begin_shot(&flow_state, "flow-churn-shot",
        "espresso", 1, 75, 40.0f, 30.0f));
    FakeUart timed = {};
    timed.state = &flow_state;
    timed.fake_time_us = 1050000U;
    timed.last_command_us = 1000000U;
    timed.has_command = true;
    timed.next_flow_sample_us = 1100000U;
    timed.flow_during_ack_once = true;
    timed.set_ack_delay_us = 250000U;
    CHECK(coffee_pump_strength_apply_target(timed) ==
          COFFEE_PUMP_TRANSACTION_APPLIED);
    CHECK(flow_state.desired_percent == 75 &&
          flow_state.flow.reason == COFFEE_PUMP_FLOW_REASON_CALIBRATION_MISSING);
    CHECK(timed.set_writes == 1 && timed.set_acks == 1 &&
          timed.last_set_value == 75 && timed.level_reads == 0 &&
          timed.frequency_reads == 0);
    return 0;
}

static int test_pump_retry_backoff_schedule() {
    coffee_pump_strength_retry_state_t retry = {};
    const uint64_t delays_us[] = {
        10000U, 20000U, 40000U, 80000U, 160000U, 320000U,
        640000U, 1280000U, 2560000U, 5120000U, 10240000U};
    uint64_t now_us = 1000000U;
    for (size_t failure = 0;
         failure < sizeof(delays_us) / sizeof(delays_us[0]); ++failure) {
        coffee_pump_strength_retry_failed(&retry, now_us);
        const uint64_t deadline = now_us + delays_us[failure];
        CHECK(retry.consecutive_failures == failure + 1U &&
              retry.next_retry_at_us == deadline);
        for (uint64_t notification_us = now_us + 1000U;
             notification_us < deadline;
             notification_us += 50000U) {
            CHECK(coffee_pump_strength_retry_wait_remaining_us(
                      &retry, notification_us) == deadline - notification_us &&
                  retry.next_retry_at_us == deadline);
        }
        CHECK(coffee_pump_strength_retry_wait_remaining_us(&retry, deadline) == 0);
        now_us = deadline;
    }
    coffee_pump_strength_retry_succeeded(&retry);
    CHECK(retry.consecutive_failures == 0 && retry.next_retry_at_us == 0 &&
          coffee_pump_strength_retry_wait_remaining_us(&retry, now_us) == 0);
    coffee_pump_strength_retry_failed(&retry, now_us);
    CHECK(retry.consecutive_failures == 1 &&
          retry.next_retry_at_us == now_us + 10000U);
    retry.consecutive_failures = 51;
    coffee_pump_strength_retry_failed(&retry, now_us);
    CHECK(retry.next_retry_at_us == UINT64_MAX);
    retry.consecutive_failures = UINT8_MAX;
    coffee_pump_strength_retry_failed(&retry, now_us);
    CHECK(retry.consecutive_failures == UINT8_MAX &&
          retry.next_retry_at_us == UINT64_MAX);
    coffee_pump_strength_retry_succeeded(&retry);
    coffee_pump_strength_retry_failed(&retry, UINT64_MAX - 5000U);
    CHECK(retry.next_retry_at_us == UINT64_MAX);
    return 0;
}

static int test_pump_auto_retry_same_percent() {
    coffee_pump_strength_state_t state = {};
    coffee_pump_strength_init(&state);
    coffee_pump_strength_worker_available(&state, true, nullptr);
    CHECK(coffee_pump_strength_flow_configure(&state, false, 1000, 0));
    CHECK(coffee_pump_strength_select_recipe(&state, "espresso", 1, 73));
    coffee_pump_strength_startup_calibration_update(&state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    state.acknowledged_valid = 1;
    state.acknowledged_percent = COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT;
    state.idle_apply_pending = 1;
    coffee_pump_link_status_t link = {};
    CHECK(coffee_pump_link_uart_level(&link, 0));
    FakeUart transport = {};
    transport.state = &state;
    transport.link = &link;
    transport.set_ack = false;
    CHECK(coffee_pump_strength_apply_target(transport) ==
          COFFEE_PUMP_TRANSACTION_SET_NO_ACK);
    coffee_pump_strength_failure(&state, "set_no_ack");
    coffee_pump_strength_retry_state_t retry = {};
    coffee_pump_strength_retry_failed(&retry, transport.fake_time_us);
    CHECK(state.set_ack_uncertain && state.recovery_pending &&
          state.acknowledged_percent == state.desired_percent &&
          state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          strcmp(state.error, "set_no_ack") == 0 &&
          retry.next_retry_at_us == transport.fake_time_us + 10000U);
    uint8_t target = 0;
    bool shot_active = false;
    char shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(coffee_pump_strength_target_snapshot(&state, &target,
              &shot_active, shot_id) &&
          target == COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT && !shot_active);

    transport.fake_time_us = retry.next_retry_at_us;
    transport.set_ack = true;
    CHECK(coffee_pump_strength_retry_wait_remaining_us(&retry,
              transport.fake_time_us) == 0 &&
          coffee_pump_strength_apply_target(transport) ==
              COFFEE_PUMP_TRANSACTION_APPLIED &&
          transport.last_set_value == COFFEE_PUMP_STRENGTH_DEFAULT_PERCENT &&
          !state.set_ack_uncertain && !state.recovery_pending &&
          state.readiness == COFFEE_PUMP_STRENGTH_READY &&
          state.error[0] == '\0');
    coffee_pump_strength_retry_succeeded(&retry);
    CHECK(!coffee_pump_strength_target_snapshot(&state, &target,
              &shot_active, shot_id) &&
          coffee_pump_strength_apply_target(transport) ==
              COFFEE_PUMP_TRANSACTION_STALE &&
          transport.set_writes == 2 && transport.frequency_reads == 0 &&
          transport.level_reads == 0 && transport.event_count == 3 &&
          memcmp(transport.events, "SSA", 3) == 0 &&
          transport.command_gaps_valid());
    return 0;
}

static int test_preinfusion_stage_contract() {
    coffee_preinfusion_controller_t controller = {};
    CHECK(coffee_preinfusion_begin(&controller, true, 26, 3000, 5.0f,
                                   1000000U));
    CHECK(controller.phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE);
    CHECK(controller.acquisition_deadline_us == 31000000U);
    CHECK(!coffee_preinfusion_observe(&controller, true, 2000000U,
        true, true, 2500, 5.0f));
    CHECK(controller.phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE);
    CHECK(coffee_preinfusion_observe(&controller, true, 2100000U,
        true, true, 3000, 5.0f));
    CHECK(controller.phase == COFFEE_PREINFUSION_BLOOM &&
          controller.bloom_start_us == 2100000U &&
          controller.bloom_deadline_us == 7100000U);
    CHECK(!coffee_preinfusion_observe(&controller, true, 7000000U,
        false, false, 0, 5.0f));
    CHECK(controller.phase == COFFEE_PREINFUSION_BLOOM);
    CHECK(coffee_preinfusion_observe(&controller, true, 7100000U,
        false, false, 0, 5.0f));
    CHECK(controller.phase == COFFEE_PREINFUSION_BREWING &&
          controller.bloom_end_us == 7100000U &&
          controller.normal_brew_start_us == 7100000U);
    CHECK(!coffee_preinfusion_observe(&controller, true, 7200000U,
        false, false, 0, 5.0f));
    CHECK(controller.phase == COFFEE_PREINFUSION_BREWING);

    coffee_preinfusion_controller_t below_zero = {};
    CHECK(coffee_preinfusion_begin(&below_zero, true, 30, 3000, 5.0f,
                                   1000000U));
    CHECK(!coffee_preinfusion_observe(&below_zero, true, 1100000U,
        true, true, -100, 5.0f));
    CHECK(below_zero.phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE);
    CHECK(!coffee_preinfusion_observe(&below_zero, true, 1200000U,
        true, true, 0, 5.0f));
    CHECK(below_zero.phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE);
    CHECK(coffee_preinfusion_observe(&below_zero, true, 1300000U,
        true, true, 3000, 5.0f));
    CHECK(below_zero.phase == COFFEE_PREINFUSION_BLOOM);

    coffee_preinfusion_controller_t stale = {};
    CHECK(coffee_preinfusion_begin(&stale, true, 30, 3000, 5.0f,
                                   1000000U));
    CHECK(coffee_preinfusion_observe(&stale, true, 1100000U,
        true, false, 3000, 5.0f));
    CHECK(stale.phase == COFFEE_PREINFUSION_FAILED &&
          stale.failure_reason ==
            COFFEE_PREINFUSION_FAILURE_PRESSURE_UNAVAILABLE);

    coffee_preinfusion_controller_t timeout = {};
    CHECK(coffee_preinfusion_begin(&timeout, true, 30, 3000, 5.0f,
                                   1000000U));
    CHECK(coffee_preinfusion_observe(&timeout, true, 31000000U,
        true, true, 2999, 5.0f));
    CHECK(timeout.phase == COFFEE_PREINFUSION_FAILED &&
          timeout.failure_reason ==
            COFFEE_PREINFUSION_FAILURE_PRESSURE_TIMEOUT);

    coffee_preinfusion_controller_t interrupted = {};
    CHECK(coffee_preinfusion_begin(&interrupted, true, 30, 3000, 5.0f,
                                   1000000U));
    CHECK(coffee_preinfusion_observe(&interrupted, true, 2000000U,
        true, true, 3000, 5.0f));
    CHECK(!coffee_preinfusion_observe(&interrupted, false, 3500000U,
        false, false, 0, 5.0f));
    CHECK(interrupted.bloom_end_us == 3500000U &&
          interrupted.normal_brew_start_us == 0U);

    coffee_preinfusion_controller_t interrupted_hold = {};
    CHECK(coffee_preinfusion_begin(&interrupted_hold, true, 30, 3000,
        5.0f, 1000000U, 5.0f));
    CHECK(coffee_preinfusion_observe(&interrupted_hold, true, 2000000U,
        true, true, 3000, 5.0f, 5.0f));
    CHECK(interrupted_hold.phase == COFFEE_PREINFUSION_PRESSURIZED_BLOOM &&
          interrupted_hold.bloom_start_us == 0U);
    CHECK(!coffee_preinfusion_observe(&interrupted_hold, false, 3500000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(interrupted_hold.bloom_start_us == 0U &&
          interrupted_hold.bloom_end_us == 0U);

    coffee_preinfusion_controller_t pressure_hold = {};
    CHECK(coffee_preinfusion_begin(&pressure_hold, true, 30, 3500,
        5.0f, 1000000U, 5.0f));
    CHECK(coffee_preinfusion_observe(&pressure_hold, true, 2100000U,
        true, true, 3500, 5.0f, 5.0f));
    CHECK(pressure_hold.phase == COFFEE_PREINFUSION_PRESSURIZED_BLOOM &&
          pressure_hold.bloom_start_us == 0U &&
          pressure_hold.pressurized_bloom_deadline_us == 7100000U &&
          pressure_hold.bloom_deadline_us == 0U);
    CHECK(!coffee_preinfusion_observe(&pressure_hold, true, 7000000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(coffee_preinfusion_observe(&pressure_hold, true, 7200000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(pressure_hold.phase == COFFEE_PREINFUSION_BLOOM &&
          pressure_hold.bloom_start_us == 7200000U &&
          pressure_hold.bloom_end_us == 0U &&
          pressure_hold.bloom_deadline_us == 12200000U);
    CHECK(coffee_preinfusion_observe(&pressure_hold, true, 12200000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(pressure_hold.phase == COFFEE_PREINFUSION_BREWING &&
          pressure_hold.bloom_end_us == 12200000U &&
          pressure_hold.normal_brew_start_us == 12200000U);
    return 0;
}

static int test_preinfusion_pump_phase_fences() {
    coffee_pump_strength_state_t state = {};
    coffee_pump_strength_init(&state);
    coffee_pump_strength_worker_available(&state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&state, "espresso", 1, 75));
    CHECK(coffee_pump_strength_flow_configure(&state, false, 1000, 0));
    coffee_pump_strength_startup_calibration_update(&state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    const uint32_t idle_generation = state.idle_generation;
    CHECK(coffee_pump_strength_override(&state, 42, nullptr,
                                        idle_generation));
    CHECK(coffee_pump_strength_begin_shot(&state, "preinfusion-shot",
        "espresso", 1, 75, 36.0f, 28.0f, true, 26, 3000, 5.0f,
        1000000U));
    CHECK(state.desired_percent == 26 && !state.active_override &&
          !state.idle_request_valid && !state.flow.manual_suspended &&
          state.flow.base_percent == 75.0f &&
          state.preinfusion.phase == COFFEE_PREINFUSION_ACQUIRING_PRESSURE);
    CHECK(!coffee_pump_strength_override(&state, 90,
        "preinfusion-shot", 0) && state.desired_percent == 26);

    CHECK(coffee_pump_strength_preinfusion_observe(&state, 2100000U,
        true, true, 3000, 5.0f));
    CHECK(state.preinfusion.phase == COFFEE_PREINFUSION_BLOOM &&
          state.desired_percent == 0);
    CHECK(!coffee_pump_strength_override(&state, 90,
        "preinfusion-shot", 0) && state.desired_percent == 0);
    CHECK(coffee_pump_strength_preinfusion_observe(&state, 7100000U,
        false, false, 0, 5.0f));
    CHECK(state.preinfusion.phase == COFFEE_PREINFUSION_BREWING &&
          state.desired_percent == 75 && state.flow.base_percent == 75.0f);
    CHECK(coffee_pump_strength_override(&state, 56,
        "preinfusion-shot", 0) && state.active_override &&
        state.desired_percent == 56);
    CHECK(coffee_pump_strength_end_shot(&state, "preinfusion-shot") &&
          !state.preinfusion.enabled && !state.active_override);

    CHECK(coffee_pump_strength_begin_shot(&state, "pressure-hold-shot",
        "espresso", 1, 75, 36.0f, 28.0f, true, 26, 3000, 5.0f,
        2000000U, 5.0f));
    CHECK(coffee_pump_strength_preinfusion_observe(&state, 2500000U,
        true, true, 3000, 5.0f, 5.0f));
    CHECK(state.preinfusion.phase == COFFEE_PREINFUSION_PRESSURIZED_BLOOM &&
          state.preinfusion.bloom_start_us == 0 &&
          state.desired_percent == 26 &&
          coffee_pump_strength_preinfusion_set_drive(&state, 34) &&
          state.desired_percent == 34);
    CHECK(!coffee_pump_strength_override(&state, 90,
        "pressure-hold-shot", 0) && state.desired_percent == 34);
    CHECK(coffee_pump_strength_preinfusion_observe(&state, 7600000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(state.preinfusion.phase == COFFEE_PREINFUSION_BLOOM &&
          state.desired_percent == 0 &&
          state.preinfusion.bloom_start_us == 7600000U);
    CHECK(coffee_pump_strength_preinfusion_observe(&state, 12600000U,
        false, false, 0, 5.0f, 5.0f));
    CHECK(state.preinfusion.phase == COFFEE_PREINFUSION_BREWING &&
          state.desired_percent == 75);
    return 0;
}

int main() {
    CHECK(!test_preinfusion_stage_contract());
    CHECK(!test_preinfusion_pump_phase_fences());
    CHECK(!test_dimmerlink_i2c_transport_and_migration());
    CHECK(!test_dimmerlink_interface_change_is_preempted_by_shot());
    if (!test_native_flow_controller()) return 1;
    CHECK(!test_brew_flush_temporary_target_restores_and_fences_owners());
    CHECK(!test_flow_enable_preserves_manual_base_and_priority());
    CHECK(!test_idle_pump_set_and_recipe_handoff());
    CHECK(!test_pump_retry_backoff_schedule());
    CHECK(!test_pump_auto_retry_same_percent());
    coffee_pump_strength_state_t error_copy_state = {};
    coffee_pump_strength_init(&error_copy_state);
    char long_error[COFFEE_PUMP_STRENGTH_ERROR_BYTES + 5] = {};
    memset(long_error, 'E', sizeof(long_error) - 1);
    coffee_pump_strength_set_error(&error_copy_state, long_error);
    CHECK(strlen(error_copy_state.error) ==
          sizeof(error_copy_state.error) - 1 &&
          memcmp(error_copy_state.error, long_error,
                 sizeof(error_copy_state.error) - 1) == 0 &&
          error_copy_state.error[sizeof(error_copy_state.error) - 1] == '\0');
    coffee_pump_strength_set_error(&error_copy_state, "");
    CHECK(error_copy_state.error[0] == '\0');
    coffee_pump_strength_set_error(&error_copy_state, long_error);
    coffee_pump_strength_set_error(&error_copy_state, nullptr);
    CHECK(error_copy_state.error[0] == '\0');

    coffee_pump_strength_state_t state = {};
    coffee_pump_strength_init(&state);
    coffee_pump_strength_worker_available(&state, true, nullptr);
    CHECK(coffee_pump_strength_flow_configure(&state, false, 1000, 0));
    CHECK(state.selected_percent == 100 && state.idle_generation == 1);
    CHECK(coffee_pump_strength_select_recipe(&state, "espresso", 1, 63));
    CHECK(state.desired_percent == 100 && state.desired_valid);

    const uint32_t old_idle_generation = state.idle_generation;
    const uint32_t uncalibrated_generation = state.desired_generation;
    CHECK(!coffee_pump_strength_override(&state, 0, nullptr,
                                         old_idle_generation));
    CHECK(!coffee_pump_strength_reset(&state, nullptr, old_idle_generation) &&
          state.idle_generation == old_idle_generation &&
          state.desired_generation == uncalibrated_generation &&
          !state.idle_request_valid && !state.idle_apply_pending &&
          !state.pending_override);
    CHECK(!coffee_pump_strength_override(&state, 101, nullptr,
                                         state.idle_generation));

    CHECK(coffee_pump_strength_select_recipe(&state, "espresso", 2, 72));
    CHECK(state.desired_percent == 100 && !state.pending_override);
    const uint32_t new_idle_generation = state.idle_generation;
    CHECK(!coffee_pump_strength_override(&state, 0, nullptr,
                                         new_idle_generation));
    CHECK(!coffee_pump_strength_reset(&state, nullptr, new_idle_generation) &&
          !state.idle_request_valid && !state.idle_apply_pending &&
          !state.pending_override);
    const uint32_t pending_generation = state.idle_generation;
    CHECK(coffee_pump_strength_begin_shot(&state, "shot-a", "espresso", 2, 72));
    CHECK(state.shot_active && !state.pending_override &&
          !state.active_override && !state.idle_request_valid &&
          !state.idle_apply_pending && state.desired_percent == 72);
    CHECK(state.idle_generation != pending_generation);
    CHECK(!coffee_pump_strength_override(&state, 10, "other-shot", 0));
    CHECK(!coffee_pump_strength_reset(&state, "other-shot", 0));

    uint8_t get_command[3] = {};
    uint8_t set_command[4] = {};
    const uint8_t expected_get[] = {0x02, 0x47, 0x00};
    const uint8_t expected_zero_set[] = {0x02, 0x53, 0x00, 0x00};
    CHECK(coffee_pump_strength_encode_get(get_command));
    CHECK(memcmp(get_command, expected_get, sizeof(expected_get)) == 0);
    CHECK(coffee_pump_strength_encode_set(0, set_command));
    CHECK(memcmp(set_command, expected_zero_set, sizeof(expected_zero_set)) == 0);
    CHECK(coffee_pump_strength_encode_set(100, set_command));
    CHECK(set_command[0] == 0x02 && set_command[1] == 0x53 &&
          set_command[2] == 0 && set_command[3] == 100);
    CHECK(!coffee_pump_strength_encode_set(101, set_command));
    uint8_t frequency_command[2] = {};
    CHECK(coffee_pump_strength_encode_frequency(frequency_command));
    CHECK(frequency_command[0] == 0x02 && frequency_command[1] == 0x52);
    const uint8_t frequency_reply[] = {0x00, 49};
    const uint8_t bad_frequency_reply[] = {0x00, 33};
    uint8_t frequency_hz = 0;
    CHECK(coffee_pump_strength_decode_frequency(frequency_reply,
        sizeof(frequency_reply), &frequency_hz) && frequency_hz == 49 &&
        coffee_pump_strength_frequency_plausible(frequency_hz));
    CHECK(coffee_pump_strength_decode_frequency(bad_frequency_reply,
        sizeof(bad_frequency_reply), &frequency_hz) && frequency_hz == 33 &&
        !coffee_pump_strength_frequency_plausible(frequency_hz));
    CHECK(COFFEE_PUMP_STRENGTH_UART_ID == 2 &&
          COFFEE_PUMP_STRENGTH_UART_BAUD == 115200 &&
          COFFEE_PUMP_STRENGTH_UART_TX_GPIO == 1 &&
          COFFEE_PUMP_STRENGTH_UART_RX_GPIO == 2 &&
          COFFEE_PUMP_STRENGTH_I2C_SDA_GPIO == 2 &&
          COFFEE_PUMP_STRENGTH_I2C_SCL_GPIO == 1);
    CHECK(coffee_core_s3_external_output_unsafe(
        false, false, true, false, false, true, 5000));
    CHECK(coffee_core_s3_external_output_unsafe(
        true, false, true, false, false, false, 0));
    CHECK(coffee_core_s3_external_output_unsafe(
        true, false, true, false, true, false, 0));
    CHECK(!coffee_core_s3_external_output_unsafe(
        true, true, true, false, false, true, 5000));
    CHECK(!coffee_core_s3_external_output_unsafe(
        true, false, false, false, false, true, 5000));
    CHECK(!coffee_core_s3_external_output_unsafe(
        true, false, true, true, true, false, 0));
    CHECK(!coffee_core_s3_external_output_unsafe(
        true, false, true, true, false, true, 4000));
    CHECK(coffee_core_s3_external_output_unsafe(
        true, false, true, true, false, true, 4001));
    CHECK(COFFEE_PUMP_STRENGTH_RX_BUFFER_SIZE(128) == 256 &&
          COFFEE_PUMP_STRENGTH_RX_BUFFER_SIZE(128) > 128 &&
          COFFEE_PUMP_STRENGTH_RX_BUFFER_SIZE(0) == 0);

    coffee_pump_link_status_t link = {};
    FakeUart delayed_uart = {};
    delayed_uart.link = &link;
    delayed_uart.boot_get_ack = false;
    CHECK(!coffee_pump_link_boot_probe_uart(delayed_uart, &link));
    CHECK(delayed_uart.uart_starts == 1 && delayed_uart.boot_gets == 1 &&
          delayed_uart.uart_stops == 0 && delayed_uart.i2c_calls == 0 &&
          delayed_uart.migration_calls == 0);
    CHECK(link.interface_mode == COFFEE_PUMP_INTERFACE_UNKNOWN &&
          !link.interface_connected && !link.dimmer_level_valid &&
          strcmp(link.interface_error, "uart_get_no_fresh_reply") == 0);

    coffee_pump_strength_state_t delayed_state = {};
    coffee_pump_strength_init(&delayed_state);
    coffee_pump_strength_worker_available(&delayed_state, true, nullptr);
    CHECK(coffee_pump_strength_select_recipe(&delayed_state,
        "espresso", 1, 63));
    CHECK(coffee_pump_strength_begin_shot(&delayed_state,
        "delayed-uart-shot", "espresso", 1, 63));
    delayed_uart.state = &delayed_state;
    const auto delayed_applied = coffee_pump_strength_apply_target(delayed_uart);
    CHECK(delayed_applied == COFFEE_PUMP_TRANSACTION_APPLIED &&
          !delayed_state.calibration_ready &&
          delayed_state.acknowledged_valid &&
          delayed_state.acknowledged_percent == 63 && link.interface_connected &&
          link.interface_mode == COFFEE_PUMP_INTERFACE_UART &&
          delayed_uart.frequency_reads == 0 && delayed_uart.level_reads == 0 &&
          delayed_uart.set_writes == 1 && delayed_uart.set_acks == 1 &&
          link.interface_error[0] == '\0');
    CHECK(delayed_uart.uart_starts == 1 && delayed_uart.boot_gets == 1 &&
          delayed_uart.uart_stops == 0 && delayed_uart.i2c_calls == 0 &&
          delayed_uart.migration_calls == 0 &&
          delayed_uart.command_gaps_valid());

    const uint8_t startup_banner[] = {'D', 'I', 'M', 'M', 'E', 'R', 0x00, 49};
    coffee_pump_strength_response_parser_t parser = {};
    coffee_pump_strength_response_parser_init(&parser, 1);
    uint8_t parsed_payload = 0;
    int parser_result = 0;
    for (uint8_t byte : startup_banner) {
        parser_result = coffee_pump_strength_response_parser_feed(
            &parser, byte, &parsed_payload);
        if (parser_result != 0) break;
    }
    CHECK(parser_result == 1 && parsed_payload == 49 &&
          parser.scanned_bytes == 6);
    coffee_pump_strength_response_parser_init(&parser, 0);
    CHECK(coffee_pump_strength_response_parser_feed(&parser, 'x', nullptr) == 0);
    CHECK(coffee_pump_strength_response_parser_feed(&parser, 0x00, nullptr) == 1);
    coffee_pump_strength_response_parser_init(&parser, 1);
    int bounded_result = 0;
    for (uint8_t i = 0; i < COFFEE_PUMP_STRENGTH_RX_SCAN_MAX; ++i)
        bounded_result = coffee_pump_strength_response_parser_feed(
            &parser, 'x', &parsed_payload);
    CHECK(bounded_result == -1);

    const uint8_t ack_zero[] = {0x00, 0x00};
    const uint8_t ack_full[] = {0x00, 0x64};
    const uint8_t bad_ack[] = {0x01, 0x64};
    uint8_t level = 255;
    CHECK(coffee_pump_strength_decode_level(ack_zero, sizeof(ack_zero), &level) &&
          level == 0 && coffee_pump_link_uart_level(&link, level) &&
          link.dimmer_level_valid && link.dimmer_level_percent == 0);
    CHECK(coffee_pump_strength_decode_level(ack_full, sizeof(ack_full), &level) &&
          level == 100 && coffee_pump_link_uart_level(&link, level) &&
          link.dimmer_level_percent == 100);
    CHECK(!coffee_pump_strength_decode_level(bad_ack, sizeof(bad_ack), &level));
    CHECK(!coffee_pump_strength_decode_level(ack_zero, 1, &level));

    CHECK(coffee_pump_strength_reset(&state, "shot-a", 0));
    CHECK(!state.active_override && state.desired_percent == 72 &&
          state.readiness == COFFEE_PUMP_STRENGTH_WAITING);
    CHECK(!state.acknowledged_valid);

    const uint32_t active_generation = state.desired_generation;
    CHECK(coffee_pump_strength_override(&state, 40, "shot-a", 0));
    CHECK(state.active_override && state.desired_percent == 40);
    const uint32_t override_generation = state.desired_generation;
    CHECK(override_generation != active_generation);
    CHECK(coffee_pump_strength_end_shot(&state, "shot-a"));
    CHECK(!state.shot_active && !state.active_override && !state.reset_once &&
          state.idle_apply_pending && state.desired_percent == 100);
    CHECK(!coffee_pump_strength_override(&state, 20, "shot-a", 0));
    CHECK(!coffee_pump_strength_override(&state, 20, nullptr,
                                         pending_generation));
    CHECK(state.selected_percent == 72);
    const uint32_t end_generation = state.desired_generation;
    CHECK(state.readiness == COFFEE_PUMP_STRENGTH_WAITING &&
          !state.reset_once && state.idle_apply_pending &&
          state.desired_percent == 100 &&
          state.desired_generation == end_generation);

    coffee_pump_strength_startup_calibration_update(&state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    const uint32_t next_idle_generation = state.idle_generation;
    CHECK(coffee_pump_strength_override(&state, 55, nullptr,
                                        next_idle_generation));
    CHECK(state.idle_request_valid && state.idle_apply_pending &&
          !state.pending_override && state.desired_percent == 55);
    CHECK(coffee_pump_strength_begin_shot(&state, "shot-b", "espresso", 2, 72));
    CHECK(state.shot_active && state.active_override &&
          state.active_override_percent == 55 &&
          !state.idle_request_valid && !state.idle_apply_pending &&
          state.desired_percent == 55 && state.shot_recipe_percent == 72);
    CHECK(coffee_pump_strength_select_recipe(&state, "lungo", 1, 58));
    CHECK(state.shot_recipe_percent == 72 && state.active_override &&
          state.desired_percent == 55 && state.selected_percent == 58);
    CHECK(!coffee_pump_strength_reset(&state, nullptr, next_idle_generation));
    CHECK(!coffee_pump_strength_end_shot(&state, "shot-a"));
    CHECK(coffee_pump_strength_end_shot(&state, "shot-b"));
    CHECK(!state.reset_once && state.idle_apply_pending &&
          state.desired_percent == 100);
    uint8_t reset_target = 0;
    bool reset_active = true;
    char reset_shot_id[COFFEE_SHOT_ID_BYTES] = {};
    CHECK(coffee_pump_strength_target_snapshot(&state, &reset_target,
        &reset_active, reset_shot_id));
    CHECK(reset_target == 100 && !reset_active && state.idle_apply_pending);
    coffee_pump_strength_failure(&state, "no_ack");
    CHECK(state.readiness == COFFEE_PUMP_STRENGTH_ERROR &&
          state.desired_percent == 100 &&
          strcmp(state.error, "no_ack") == 0);
    CHECK(coffee_pump_strength_target_snapshot(&state, &reset_target,
        &reset_active, reset_shot_id) &&
        reset_target == 100 && !reset_active);

    coffee_pump_strength_transaction_result_t transaction_result;

    FakeStartupTransport startup = {};
    startup.frequency_acks[0] = true;
    startup.frequencies[0] = 49;
    startup.level_acks[0] = true;
    uint8_t startup_frequency = 0;
    uint8_t startup_level = 99;
    bool startup_frequency_valid = false;
    bool startup_level_valid = false;
    const char *startup_error = nullptr;
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    const uint8_t startup_sequence[] = {'S', 'R', 'F', 'G'};
    CHECK(transaction_result == COFFEE_PUMP_TRANSACTION_APPLIED &&
          startup.command_count == sizeof(startup_sequence) &&
          memcmp(startup.events, startup_sequence,
                 sizeof(startup_sequence)) == 0 &&
          startup_frequency_valid && startup_frequency == 49 &&
          startup_level_valid && startup_level == 0 && startup_error == nullptr &&
          startup.pump_on && startup.command_gaps_valid());
    CHECK(startup.command_times_us[1] >= 200000U &&
          startup.command_times_us[2] - startup.command_times_us[1] >= 100000U &&
          startup.command_times_us[3] - startup.command_times_us[2] >= 100000U);

    FakeStartupTransport startup_i2c_best_effort = {};
    startup_i2c_best_effort.first_set_ack = false;
    startup_i2c_best_effort.set_error = "i2c_set_no_ack";
    startup_i2c_best_effort.post_calibration_zero_required = true;
    startup_i2c_best_effort.frequency_acks[0] = true;
    startup_i2c_best_effort.frequency_acks[1] = true;
    startup_i2c_best_effort.frequencies[0] = 50;
    startup_i2c_best_effort.frequencies[1] = 50;
    startup_i2c_best_effort.level_acks[0] = true;
    startup_i2c_best_effort.level_acks[1] = true;
    startup_i2c_best_effort.levels[0] = 100;
    startup_i2c_best_effort.levels[1] = 0;
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_i2c_best_effort, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    const uint8_t i2c_startup_sequence[] = {'S', 'R', 'F', 'G', 'S', 'F', 'G'};
    CHECK(transaction_result == COFFEE_PUMP_TRANSACTION_APPLIED &&
          startup_i2c_best_effort.command_count == sizeof(i2c_startup_sequence) &&
          memcmp(startup_i2c_best_effort.events, i2c_startup_sequence,
                 sizeof(i2c_startup_sequence)) == 0 &&
          startup_i2c_best_effort.start_pump_calls == 1 &&
          startup_i2c_best_effort.pump_on &&
          startup_i2c_best_effort.set_calls == 2 &&
          startup_frequency_valid && startup_frequency == 50 &&
          startup_level_valid && startup_level == 0 && startup_error == nullptr);

    FakeStartupTransport startup_i2c_post_set_failure = {};
    startup_i2c_post_set_failure.post_calibration_zero_required = true;
    startup_i2c_post_set_failure.later_set_ack = false;
    startup_i2c_post_set_failure.set_error = "i2c_set_no_ack";
    for (size_t i = 0; i < 64; ++i) {
        startup_i2c_post_set_failure.frequency_acks[i] = true;
        startup_i2c_post_set_failure.frequencies[i] = 50;
        startup_i2c_post_set_failure.level_acks[i] = true;
        startup_i2c_post_set_failure.levels[i] = 100;
    }
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_i2c_post_set_failure, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    CHECK(transaction_result != COFFEE_PUMP_TRANSACTION_APPLIED &&
          startup_i2c_post_set_failure.start_pump_calls == 1 &&
          startup_i2c_post_set_failure.pump_on &&
          startup_i2c_post_set_failure.set_calls > 1 &&
          strcmp(startup_error, "i2c_set_no_ack") == 0);

    FakeStartupTransport startup_i2c_nonzero_readback = {};
    startup_i2c_nonzero_readback.post_calibration_zero_required = true;
    for (size_t i = 0; i < 64; ++i) {
        startup_i2c_nonzero_readback.frequency_acks[i] = true;
        startup_i2c_nonzero_readback.frequencies[i] = 50;
        startup_i2c_nonzero_readback.level_acks[i] = true;
        startup_i2c_nonzero_readback.levels[i] = 67;
    }
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_i2c_nonzero_readback, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    CHECK(transaction_result != COFFEE_PUMP_TRANSACTION_APPLIED &&
          startup_i2c_nonzero_readback.start_pump_calls == 1 &&
          startup_i2c_nonzero_readback.pump_on &&
          startup_i2c_nonzero_readback.set_calls > 1 &&
          startup_level_valid && startup_level == 67);

    FakeStartupTransport startup_uart_best_effort = {};
    startup_uart_best_effort.first_set_ack = false;
    startup_uart_best_effort.frequency_acks[0] = true;
    startup_uart_best_effort.frequencies[0] = 50;
    startup_uart_best_effort.level_acks[0] = true;
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_uart_best_effort, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    CHECK(transaction_result == COFFEE_PUMP_TRANSACTION_APPLIED &&
          startup_uart_best_effort.start_pump_calls == 1 &&
          startup_uart_best_effort.pump_on && startup_error == nullptr &&
          startup_frequency_valid && startup_frequency == 50 &&
          startup_level_valid && startup_level == 0);

    FakeStartupTransport startup_expired_with_error = {};
    startup_expired_with_error.prime_lease_us = 800000U;
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_expired_with_error, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    CHECK(transaction_result == COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED &&
          startup_expired_with_error.pump_on &&
          strcmp(startup_error, "frequency_no_ack") == 0);

    FakeStartupTransport startup_bad_frequency = {};
    for (size_t i = 0; i < 64; ++i) {
        startup_bad_frequency.frequency_acks[i] = true;
        startup_bad_frequency.frequencies[i] = 33;
    }
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_bad_frequency, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    CHECK(transaction_result == COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT &&
          startup_frequency_valid && startup_frequency == 33 &&
          !startup_level_valid &&
          strcmp(startup_error, "implausible_frequency") == 0 &&
          startup_bad_frequency.pump_on &&
          startup_bad_frequency.now <= startup_bad_frequency.deadline + 200000U &&
          startup_bad_frequency.command_count <= 40 &&
          startup_bad_frequency.command_gaps_valid());
    for (size_t i = 0; i < startup_bad_frequency.command_count; ++i) {
        if (startup_bad_frequency.events[i] == 'F')
            CHECK(startup_bad_frequency.command_times_us[i] <
                  startup_bad_frequency.deadline);
    }

    FakeStartupTransport startup_no_reply = {};
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_no_reply, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    CHECK(transaction_result == COFFEE_PUMP_TRANSACTION_STARTUP_TIMEOUT &&
          !startup_frequency_valid && !startup_level_valid &&
          strcmp(startup_error, "frequency_no_ack") == 0 &&
          startup_no_reply.command_count > 4 &&
          startup_no_reply.command_count <= 40 &&
          startup_no_reply.command_gaps_valid());

    FakeStartupTransport startup_preempted = {};
    startup_preempted.frequency_acks[0] = true;
    startup_preempted.frequencies[0] = 50;
    startup_preempted.preempt_after_reset = true;
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_preempted, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    CHECK(transaction_result == COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED &&
          startup_preempted.command_count == 2 &&
          startup_preempted.events[0] == 'S' &&
          startup_preempted.events[1] == 'R');

    coffee_brew_input_t midpulse_input = {};
    midpulse_input.last_gicar_rx_us = 200000U;
    midpulse_input.last_lcc_rx_us = 200000U;
    midpulse_input.original_lcc_rx_us = 200000U;
    midpulse_input.brew_button_rx_us = 200000U;
    midpulse_input.steam_button_rx_us = 200000U;
    midpulse_input.hot_water_button_rx_us = 200000U;
    midpulse_input.gicar_known = 1;
    midpulse_input.lcc_known = 1;
    midpulse_input.original_lcc_known = 1;
    midpulse_input.steam_mode_known = 1;
    midpulse_input.timer_state = 2;
    midpulse_input.pump = 1;  // The startup output must not poison this gate.
    midpulse_input.valve = 1;
    FakeStartupTransport startup_stale = {};
    startup_stale.now = 600000U;
    startup_stale.safety_input = &midpulse_input;
    startup_stale.frequency_acks[0] = true;
    startup_stale.frequencies[0] = 50;
    startup_stale.level_acks[0] = true;
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_stale, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    CHECK(transaction_result == COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED &&
          startup_stale.pump_on && startup_stale.now == 800000U &&
          startup_stale.command_count == 1 &&
          startup_stale.events[0] == 'S' &&
          !startup_frequency_valid && !startup_level_valid);

    coffee_brew_input_t steam_input = midpulse_input;
    steam_input.last_gicar_rx_us = 600000U;
    steam_input.last_lcc_rx_us = 600000U;
    steam_input.original_lcc_rx_us = 600000U;
    steam_input.brew_button_rx_us = 600000U;
    steam_input.steam_button_rx_us = 600000U;
    steam_input.hot_water_button_rx_us = 600000U;
    FakeStartupTransport startup_steam = {};
    startup_steam.now = 600000U;
    startup_steam.safety_input = &steam_input;
    startup_steam.steam_after_wait = true;
    startup_steam.frequency_acks[0] = true;
    startup_steam.frequencies[0] = 50;
    startup_steam.level_acks[0] = true;
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_steam, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    CHECK(transaction_result == COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED &&
          startup_steam.pump_on && startup_steam.command_count == 1 &&
          startup_steam.events[0] == 'S' && steam_input.steam_mode &&
          !startup_frequency_valid && !startup_level_valid);

    FakeStartupTransport startup_cancelled_during_get = {};
    startup_cancelled_during_get.frequency_acks[0] = true;
    startup_cancelled_during_get.frequencies[0] = 50;
    startup_cancelled_during_get.level_acks[0] = true;
    startup_cancelled_during_get.preempt_after_level_read = true;
    transaction_result = coffee_pump_strength_startup_calibration_attempt(
        startup_cancelled_during_get, &startup_frequency, &startup_level,
        &startup_frequency_valid, &startup_level_valid, &startup_error);
    CHECK(transaction_result == COFFEE_PUMP_TRANSACTION_STARTUP_PREEMPTED &&
          startup_cancelled_during_get.command_count == 4 &&
          startup_cancelled_during_get.events[0] == 'S' &&
          startup_cancelled_during_get.events[1] == 'R' &&
          startup_cancelled_during_get.events[2] == 'F' &&
          startup_cancelled_during_get.events[3] == 'G' &&
          startup_frequency_valid && startup_frequency == 50 &&
          !startup_level_valid && startup_level == 0);
    CHECK(coffee_pump_strength_startup_retry_wait_required(
              11000000U, 1000000U) &&
          !coffee_pump_strength_startup_retry_wait_required(
              10000000U, 10000000U));

    coffee_pump_strength_state_t deferred_startup_state = {};
    coffee_pump_strength_init(&deferred_startup_state);
    CHECK(coffee_pump_strength_select_recipe(&deferred_startup_state,
        "espresso", 1, 60));
    coffee_pump_strength_startup_calibration_update(&deferred_startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    const uint32_t deferred_idle_generation =
        deferred_startup_state.idle_generation;
    CHECK(coffee_pump_strength_override(&deferred_startup_state, 40, nullptr,
                                        deferred_idle_generation) &&
          deferred_startup_state.idle_request_valid &&
          deferred_startup_state.idle_apply_pending &&
          !deferred_startup_state.pending_override &&
          deferred_startup_state.desired_percent == 40);
    const uint32_t pending_idle_generation =
        deferred_startup_state.idle_generation;
    CHECK(coffee_pump_strength_reset(&deferred_startup_state, nullptr,
        pending_idle_generation) &&
        !deferred_startup_state.idle_request_valid &&
        deferred_startup_state.idle_apply_pending &&
        !deferred_startup_state.pending_override &&
        deferred_startup_state.desired_percent == 100);
    CHECK(coffee_pump_strength_begin_shot(&deferred_startup_state,
        "reset-before-start", "espresso", 1, 60));
    CHECK(deferred_startup_state.shot_active &&
          !deferred_startup_state.active_override &&
          !deferred_startup_state.idle_request_valid &&
          deferred_startup_state.desired_percent == 60);

    coffee_pump_strength_state_t startup_state = {};
    coffee_pump_strength_init(&startup_state);
    coffee_pump_strength_worker_available(&startup_state, true, nullptr);
    const uint32_t startup_desired_generation =
        startup_state.desired_generation;
    coffee_pump_strength_startup_calibration_update(&startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_READY, true, 49, true, 0, nullptr);
    CHECK(startup_state.startup_calibration_valid &&
          startup_state.startup_calibration_frequency_valid &&
          startup_state.startup_calibration_get_valid &&
          startup_state.startup_calibration_get_percent == 0 &&
          startup_state.frequency_valid && startup_state.frequency_hz == 49 &&
          startup_state.calibration_ready &&
          startup_state.desired_generation != startup_desired_generation &&
          startup_state.desired_percent == 100 &&
          startup_state.idle_apply_pending && !startup_state.shot_active);
    CHECK(coffee_pump_strength_begin_shot(&startup_state, "startup-shot",
        "espresso", 2, 75));
    CHECK(startup_state.shot_active && startup_state.frequency_valid &&
          startup_state.frequency_hz == 49 && startup_state.calibration_ready &&
          startup_state.desired_percent == 75 &&
          !startup_state.active_override &&
          !startup_state.idle_request_valid);
    FakeUart startup_cached_frequency = {};
    startup_cached_frequency.state = &startup_state;
    startup_cached_frequency.link = &link;
    CHECK(coffee_pump_strength_apply_target(startup_cached_frequency) ==
          COFFEE_PUMP_TRANSACTION_APPLIED);
    const uint8_t startup_cached_sequence[] = {'S', 'A'};
    CHECK(startup_cached_frequency.event_count ==
              sizeof(startup_cached_sequence) &&
          memcmp(startup_cached_frequency.events, startup_cached_sequence,
                 sizeof(startup_cached_sequence)) == 0 &&
          startup_state.frequency_valid && startup_state.frequency_hz == 49 &&
          startup_state.acknowledged_valid &&
          startup_state.acknowledged_percent == 75 &&
          !startup_state.idle_apply_pending);
    coffee_pump_strength_startup_calibration_update(&startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_VERIFYING, false, 0, false, 0,
        "frequency_no_ack");
    CHECK(!startup_state.startup_calibration_valid &&
          !startup_state.startup_calibration_frequency_valid &&
          !startup_state.frequency_valid && !startup_state.calibration_ready &&
          strcmp(startup_state.startup_calibration_error,
                 "frequency_no_ack") == 0);
    char last_attempt_error[COFFEE_PUMP_STRENGTH_ERROR_BYTES] = {};
    snprintf(last_attempt_error, sizeof(last_attempt_error), "%s",
             "i2c_set_no_ack");
    coffee_pump_strength_startup_calibration_update(&startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT, false, 0, false, 0,
        last_attempt_error);
    CHECK(startup_state.startup_calibration_state ==
              COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT &&
          strcmp(startup_state.startup_calibration_error,
                 "i2c_set_no_ack") == 0);
    coffee_pump_strength_startup_calibration_update(&startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_RETRY_WAIT, false, 0, false, 0,
        last_attempt_error);
    CHECK(strcmp(startup_state.startup_calibration_error,
                 "i2c_set_no_ack") == 0);
    coffee_pump_strength_startup_calibration_update(&startup_state,
        COFFEE_PUMP_STARTUP_CALIBRATION_PRIMING, false, 0, false, 0, nullptr);
    CHECK(startup_state.startup_calibration_error[0] == '\0');
    return 0;
}
