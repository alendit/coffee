#include "shot_recorder.h"

namespace {
struct Message {
    uint64_t at, expected;
    float temperature, offset;
    uint32_t flags;
    uint8_t action, status, reason, reserved;
    const char *text;
    const coffee_shot_start_t *start;
    const coffee_shot_thermal_observation_t *thermal;
    const coffee_shot_scale_event_t *scale;
    const coffee_pressure_event_t *pressure;
    const coffee_shot_preinfusion_t *preinfusion;
    const coffee_profile_trace_entry_t *trace;
    const coffee_capture_record_t *capture;
    coffee_shot_live_summary_t *live;
    coffee_shot_stop_scale_sample_t *stop;
    char *discarded;
};
static_assert(sizeof(Message) == (sizeof(void*) == 4 ? 80 : 120), "recorder message");
extern "C" uint64_t coffee_recorder_step(void *, Message *);
}

#ifndef ESP_PLATFORM
extern "C" void coffee_record_configure(void *, coffee_shot_emit_fn, void *,
                                         coffee_shot_start_fn, void *);
void CoffeeShotRecorder::configure(coffee_shot_emit_fn emit, void *emitter,
                                   coffee_shot_start_fn start, void *identity) {
    coffee_record_configure(owner_, emit, emitter, start, identity);
}
#endif

void CoffeeShotRecorder::native_request(uint64_t at, const char *id,
                                        const coffee_shot_start_t *start) {
    Message m = {};
    m.action = COFFEE_RECORD_REQUEST;
    m.at = at;
    m.text = id;
    m.start = start;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::native_admission(uint64_t at) {
    Message m = {};
    m.action = COFFEE_RECORD_ADMIT;
    m.at = at;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::native_start(uint64_t at) {
    Message m = {};
    m.action = COFFEE_RECORD_START;
    m.at = at;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::native_normal_brew_start(uint64_t at) {
    Message m = {};
    m.action = COFFEE_RECORD_NORMAL;
    m.at = at;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::native_cancel(uint64_t at) {
    Message m = {};
    m.action = COFFEE_RECORD_CANCEL;
    m.at = at;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::stale_machine(uint64_t at) {
    Message m = {};
    m.action = COFFEE_RECORD_STALE;
    m.at = at;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::uart_run_boundary(uint64_t at) {
    Message m = {};
    m.action = COFFEE_RECORD_BOUNDARY;
    m.at = at;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::advance_pressure_watermark(uint64_t at) {
    Message m = {};
    m.action = COFFEE_RECORD_PRESSURE_WATERMARK;
    m.at = at;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::advance_scale_watermark(uint64_t at) {
    Message m = {};
    m.action = COFFEE_RECORD_SCALE_WATERMARK;
    m.at = at;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::native_stop(uint64_t at, uint8_t status, uint8_t reason,
                                     const char *text) {
    Message m = {};
    m.action = COFFEE_RECORD_STOP;
    m.at = at;
    m.status = status;
    m.reason = reason;
    m.text = text;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::native_close_thermal_recovery(uint64_t at, uint8_t reason) {
    Message m = {};
    m.action = COFFEE_RECORD_CLOSE;
    m.at = at;
    m.reason = reason;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::profile_transition(const char *id, uint64_t at,
        const coffee_profile_trace_entry_t &entry) {
    Message m = {};
    m.action = COFFEE_RECORD_PROFILE;
    m.text = id;
    m.at = at;
    m.trace = &entry;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::qualified_cycle(uint64_t at, float temperature, float offset,
                                         bool running) {
    Message m = {};
    m.action = COFFEE_RECORD_CYCLE;
    m.at = at;
    m.temperature = temperature;
    m.offset = offset;
    m.status = running;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::transport_gap(uint64_t at, uint32_t flags) {
    Message m = {};
    m.action = COFFEE_RECORD_GAP;
    m.at = at;
    m.flags = flags;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::thermal_observation(const coffee_shot_thermal_observation_t &value) {
    Message m = {};
    m.action = COFFEE_RECORD_THERMAL;
    m.thermal = &value;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::scale_event(const coffee_shot_scale_event_t &value) {
    Message m = {};
    m.action = COFFEE_RECORD_SCALE;
    m.scale = &value;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::pressure_event(const coffee_pressure_event_t &value) {
    Message m = {};
    m.action = COFFEE_RECORD_PRESSURE;
    m.pressure = &value;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::preinfusion_update(const coffee_shot_preinfusion_t &value) {
    Message m = {};
    m.action = COFFEE_RECORD_PREINFUSION;
    m.preinfusion = &value;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::capture_output(const coffee_capture_record_t &value) {
    Message m = {};
    m.action = COFFEE_RECORD_CAPTURE;
    m.capture = &value;
    (void)coffee_recorder_step(owner_, &m);
}

bool CoffeeShotRecorder::discard_current(uint64_t at, uint64_t expected, char *dest,
                                         size_t capacity) {
    Message m = {};
    m.action = COFFEE_RECORD_DISCARD;
    m.at = at;
    m.expected = expected;
    char id[COFFEE_SHOT_ID_BYTES] = {};
    m.discarded = id;
    if (!coffee_recorder_step(owner_, &m)) return false;
    if (dest && capacity) {
        size_t length = strnlen(id, sizeof(id));
        if (length >= capacity) length = capacity - 1;
        memcpy(dest, id, length);
        dest[length] = 0;
    }
    return true;
}

void CoffeeShotRecorder::live_summary(coffee_shot_live_summary_t *live) const {
    Message m = {};
    m.action = COFFEE_RECORD_LIVE;
    m.live = live;
    (void)coffee_recorder_step(owner_, &m);
}

void CoffeeShotRecorder::stop_input_scale_sample(coffee_shot_stop_scale_sample_t *stop) const {
    Message m = {};
    m.action = COFFEE_RECORD_STOP_SAMPLE;
    m.stop = stop;
    (void)coffee_recorder_step(owner_, &m);
}

bool CoffeeShotRecorder::thermal_cup_onset(uint64_t *at) const {
    Message m = {};
    m.action = COFFEE_RECORD_ONSET;
    uint64_t value = coffee_recorder_step(owner_, &m);
    if (value && at) *at = value;
    return value != 0;
}

bool CoffeeShotRecorder::owns_native_lifecycle(const char *id) const {
    Message m = {};
    m.action = COFFEE_RECORD_OWNS;
    m.text = id;
    return coffee_recorder_step(owner_, &m);
}

bool CoffeeShotRecorder::active() const {
    Message m = {};
    m.action = COFFEE_RECORD_ACTIVE_NOW;
    return coffee_recorder_step(owner_, &m);
}

bool CoffeeShotRecorder::tail_active() const {
    Message m = {};
    m.action = COFFEE_RECORD_TAIL;
    return coffee_recorder_step(owner_, &m);
}

bool CoffeeShotRecorder::thermal_recording_active() const {
    Message m = {};
    m.action = COFFEE_RECORD_TRACING;
    return coffee_recorder_step(owner_, &m);
}

bool CoffeeShotRecorder::thermal_recovery_active() const {
    Message m = {};
    m.action = COFFEE_RECORD_RECOVERING;
    return coffee_recorder_step(owner_, &m);
}

uint8_t CoffeeShotRecorder::partial_cycles() const {
    Message m = {};
    m.action = COFFEE_RECORD_PARTIAL;
    return coffee_recorder_step(owner_, &m);
}

uint64_t CoffeeShotRecorder::last_closed_interval_us() const {
    Message m = {};
    m.action = COFFEE_RECORD_LAST;
    return coffee_recorder_step(owner_, &m);
}

uint32_t CoffeeShotRecorder::pending_scale_depth() const {
    Message m = {};
    m.action = COFFEE_RECORD_SCALE_DEPTH;
    return coffee_recorder_step(owner_, &m);
}

uint32_t CoffeeShotRecorder::pending_scale_high_water() const {
    Message m = {};
    m.action = COFFEE_RECORD_SCALE_HIGH;
    return coffee_recorder_step(owner_, &m);
}

uint32_t CoffeeShotRecorder::pending_scale_dropped() const {
    Message m = {};
    m.action = COFFEE_RECORD_SCALE_DROPPED;
    return coffee_recorder_step(owner_, &m);
}

uint32_t CoffeeShotRecorder::pending_pressure_depth() const {
    Message m = {};
    m.action = COFFEE_RECORD_PRESSURE_DEPTH;
    return coffee_recorder_step(owner_, &m);
}

uint32_t CoffeeShotRecorder::pending_pressure_high_water() const {
    Message m = {};
    m.action = COFFEE_RECORD_PRESSURE_HIGH;
    return coffee_recorder_step(owner_, &m);
}

uint32_t CoffeeShotRecorder::pending_pressure_dropped() const {
    Message m = {};
    m.action = COFFEE_RECORD_PRESSURE_DROPPED;
    return coffee_recorder_step(owner_, &m);
}
