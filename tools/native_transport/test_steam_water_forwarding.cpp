// Exercise the production UART admission/forwarding adapter and ControlCore,
// with only RTOS synchronization and byte transmission replaced by host fakes.
extern "C" {
#include "control_probe.h"
}
#include "data_plane.h"
#include "brew_observations.hpp"
#include "brew_safety.h"
#include "pump_strength_state.hpp"
#include "builtin_protocol.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

static uint64_t s_now = 3000000;
static int s_lock;
static bool s_mutex;
static BrewObservationOwner s_brew_observations = {};
static coffee_brew_input_t s_brew_input = {};
static coffee_pump_strength_state_t s_pump_strength;
static coffee_control_core_t s_core;
static struct { void *control_lock; uint8_t control_owned_mask; } coffee_uart;
#define COFFEE_CONTROL_CORE s_core
#define pdTRUE 1
#define portMAX_DELAY 0xffffffffU
#define portENTER_CRITICAL(lock) ((void)(lock))
#define portEXIT_CRITICAL(lock) ((void)(lock))
static int xSemaphoreTake(void *, unsigned) { assert(!s_mutex); s_mutex=true; return pdTRUE; }
static void xSemaphoreGive(void *) { assert(s_mutex); s_mutex=false; }
static uint64_t esp_timer_get_time() { return s_now; }
static uint64_t now_us() { return s_now; }
extern "C" void coffee_data_plane_preinfusion_stop_failed(const char *,
        uint32_t) {}
static void control_sync_owned_mask_locked() {
    assert(s_mutex);
    coffee_uart.control_owned_mask=0;
    for (unsigned i=0; i<2; ++i)
        if (coffee_control_direction_enabled(&s_core, (coffee_direction_t)i))
            coffee_uart.control_owned_mask |= 1U << i;
}
static void control_sync_owned_mask() {
    xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY);
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
}
/* INSERT_DATA_PLANE */
/* INSERT_UART_ADAPTER */

static std::vector<uint8_t> s_sent;
static unsigned s_frames;
static coffee_control_event_t s_last;
static bool s_delay_tx;
static bool flush_control_raw(unsigned, uint8_t *bytes, size_t *length, uint64_t) {
    s_sent.insert(s_sent.end(),bytes,bytes+*length); *length=0; return true;
}
static void control_sync_injection_receipt(unsigned) {}
static void add_rx_bytes(unsigned, size_t) { assert(false); }
static void record_control_capture(coffee_control_event_t *, int, uint64_t, int) { assert(false); }
static void complete_control_event(coffee_control_event_t *) {}
static void add_abandoned_bytes(size_t) { assert(false); }
static void mark_worker_fault(int) { assert(false); }
static bool send_boundary_injection(unsigned, uint32_t) { return true; }
static coffee_forward_result_t forward_control_frame(
    coffee_control_event_t *event, coffee_capture_record_t *, size_t *enqueued) {
    assert(!s_mutex);
    if (s_delay_tx) { s_now+=600000; s_delay_tx=false; }
    // Production lock_target_port repeats authorization immediately before TX.
    steam_water_prepare_event(event);
    xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY);
    assert(coffee_control_authorize_event(&s_core,event,s_now));
    xSemaphoreGive(coffee_uart.control_lock);
    s_last=*event; ++s_frames;
    s_sent.insert(s_sent.end(),event->output,event->output+event->output_length);
    *enqueued=event->output_length; return COFFEE_FORWARD_COMPLETE;
}
/* INSERT_FORWARD_INPUT */

static void fresh() {
    s_brew_input={};
    s_brew_input.now_us=s_brew_input.last_gicar_rx_us=s_now;
    s_brew_input.last_lcc_rx_us=s_brew_input.sensor_rx_us=s_now;
    s_brew_input.pump_rx_us=s_brew_input.valve_rx_us=s_now;
    s_brew_input.hot_water_button_rx_us=s_now;
    s_brew_input.sensor_temperature_c=140;
    s_brew_input.gicar_known=s_brew_input.lcc_known=1;
    s_brew_input.steam_mode_known=s_brew_input.steam_mode=1;
    s_brew_input.timer_known=1;
    s_brew_input.timer_state=COFFEE_MACHINE_TIMER_READY;
    s_brew_observations.publish_telemetry_input_locked(s_brew_input);
}
static void send(coffee_direction_t direction, bool water=false) {
    uint8_t bytes[18]={};
    const auto id=direction==COFFEE_DIR_GICAR_TO_LCC ?
        COFFEE_BUILTIN_FRAME_GICAR_REPLY : COFFEE_BUILTIN_FRAME_LCC_COMMAND;
    uint8_t payload[16]={};
    if (direction==COFFEE_DIR_GICAR_TO_LCC) payload[0]=water ? 0x20 : 0;
    else payload[1]=0x08; // Stock heater bit must survive composition.
    const auto *descriptor=coffee_builtin_frame_descriptor(id);
    assert(coffee_builtin_frame_make(id,payload,descriptor->length-2,bytes));
    s_sent.clear(); s_frames=0;
    // Match native_worker: refresh steam admission regardless of existing owner.
    const bool intercept=steam_mode_interception_required();
    const bool controlled=intercept ||
        (coffee_uart.control_owned_mask & (1U<<direction));
    if (controlled) {
        // Real UART can split packets at any byte; exercise that route too.
        for (unsigned i=0;i<descriptor->length;++i)
            assert(forward_control_input(direction,bytes+i,1,s_now));
    } else s_sent.assign(bytes,bytes+descriptor->length);
    assert(s_sent.size()==descriptor->length);
    assert(coffee_builtin_frame_validate(id,s_sent.data(),s_sent.size()));
    if (intercept) assert(s_frames==1);
}
int main() {
    coffee_control_core_init(&s_core);
    coffee_uart.control_lock=&s_lock;
    s_pump_strength.worker_available=1;
    s_pump_strength.desired_valid=s_pump_strength.acknowledged_valid=1;
    s_pump_strength.desired_percent=s_pump_strength.acknowledged_percent=61;
    assert(coffee_pump_strength_update_steam_mode(&s_pump_strength, true));
    const auto steam_target_generation = s_pump_strength.desired_generation;
    fresh();
    // No Python session, brew/steam PID owner or manual plan is installed.
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    assert((s_sent[1]&0x20)==0 && (s_last.original[1]&0x20)!=0);
    assert(s_pump_strength.desired_percent==100);
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x38)==0x18);
    for (unsigned i=0;i<30;++i) {
        s_now+=100000; fresh();
        send(COFFEE_DIR_GICAR_TO_LCC,true);
        send(COFFEE_DIR_LCC_TO_GICAR);
        assert((s_sent[2]&0x38)==0x18);
    }
    send(COFFEE_DIR_GICAR_TO_LCC,false);
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x30)==0 && s_pump_strength.desired_percent==100);
    assert(s_pump_strength.desired_generation==steam_target_generation);
    // Stale telemetry must revoke the UART lease while leaving the target set.
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    s_now+=600000;
    assert(!steam_mode_interception_required());
    assert(!coffee_control_inspect(&s_core).water_active && s_pump_strength.desired_percent==100);
    fresh();
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x30)==0x10 && s_pump_strength.desired_percent==100);
    // A worker failure invalidates both output and button interception.
    s_pump_strength.worker_available=0;
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x30)==0 && !coffee_control_inspect(&s_core).water_active);
    s_pump_strength.worker_available=1;
    s_brew_input.steam_mode=0;
    coffee_pump_strength_update_steam_mode(&s_pump_strength, false);
    s_brew_observations.publish_telemetry_input_locked(s_brew_input);
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    assert((s_sent[1]&0x20)!=0); // Ordinary hot-water remains stock.
    // Reenter with a preexisting explicit pump owner: it wins admission.
    fresh();
    assert(coffee_pump_strength_update_steam_mode(&s_pump_strength, true));
    s_pump_strength.active_override=1;
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    assert((s_sent[1]&0x20)!=0 && !coffee_control_inspect(&s_core).water_active);
    s_pump_strength.active_override=0;
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    // Field reservations also reject a late conflicting native service owner.
    assert(coffee_control_open_with_role(&s_core,"host","runtime","profile",
        1,s_now,5000,true)==COFFEE_CONTROL_OK);
    bool enabled[2]={true,false};
    const auto *f = coffee_builtin_frame_descriptor(COFFEE_BUILTIN_FRAME_LCC_COMMAND);
    coffee_control_descriptor_t descriptors[2] = {{f->length, f->header, f->checksum_start,
        f->checksum_end, f->checksum_offset, f->checksum_mask, f->hold_us, {}}, {}};
    memcpy(descriptors[0].editable_mask, f->editable_mask, f->length);
    uint8_t masks[2][COFFEE_CONTROL_MAX_FRAME_BYTES]={}; masks[0][2]=0x10;
    assert(coffee_control_service_claim(&s_core,"host",123,enabled,descriptors,
        masks,s_now,500)==COFFEE_CONTROL_ERR_CONFLICT);
    masks[0][2]=0x08; // Independent heater owner composes with water hold.
    assert(coffee_control_service_claim(&s_core,"host",123,enabled,descriptors,
        masks,s_now,500)==COFFEE_CONTROL_OK);
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x30)==0x10 && (s_sent[2]&0x08)!=0);
    // A queued candidate cannot retain pump-on after its authority expires.
    s_delay_tx=true;
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x30)==0);
    fresh();
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x30)==0x10);
    s_brew_input.steam_mode=0;
    coffee_pump_strength_update_steam_mode(&s_pump_strength, false);
    s_brew_observations.publish_telemetry_input_locked(s_brew_input);
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x30)==0 && !coffee_control_inspect(&s_core).water_active);
    assert(s_pump_strength.desired_percent==100);
    std::puts("PASS production steam water framing, UART routing and cleanup");
}
