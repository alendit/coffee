// Exercise the production UART admission/forwarding adapter and ControlCore,
// with only RTOS synchronization and byte transmission replaced by host fakes.
extern "C" {
#include "control_probe.h"
}
#include "uart_worker.h"
#include "coffee_profile_metrics.h"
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
[[maybe_unused]] static PumpOwner s_pump;
static coffee_control_core_t s_core;
static struct { void *control_lock; coffee_control_request_ledger_t control_ledger; } coffee_uart;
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
    coffee_control_publish_routes(&s_core, [](bool) { assert(s_mutex); });
}
static void control_sync_owned_mask() {
    xSemaphoreTake(coffee_uart.control_lock, portMAX_DELAY);
    control_sync_owned_mask_locked();
    xSemaphoreGive(coffee_uart.control_lock);
}
/* INSERT_DATA_PLANE */

static std::vector<uint8_t> s_sent;
static unsigned s_frames;
static coffee_control_event_t s_last;
static bool s_delay_tx;
static unsigned s_lost, s_fault, s_partial;
static uint32_t s_boundary;
static bool state_locked;
static void state_lock() { assert(!state_locked); state_locked=true; }
static void state_unlock() { assert(state_locked); state_locked=false; }
static void coffee_uart_record_control(coffee_control_event_t *, int, uint64_t, int) { assert(false); }
static coffee_uart_traffic_t traffic;
static bool s_tx_locked, s_expire, s_timeout;

static size_t s_count_written;
static int tx_io(unsigned direction, uint8_t op, const coffee_uart_tx_t *tx,
                 const coffee_control_event_t *event) {
    assert(!s_mutex);
    switch(op) {
    case COFFEE_WORKER_IO_STEAM: return coffee_data_plane_steam_water_ready();
    case COFFEE_WORKER_IO_TX_BAUD: return 9600;
    case COFFEE_WORKER_IO_TX_TICKS: return tx->ticks;
    case COFFEE_WORKER_IO_TX_LOCK:
        assert(!s_tx_locked && tx->target==1-direction);
        assert(tx->ticks == 250+(tx->length*10000+9599)/9600);
        if (s_delay_tx) { s_now+=600000; s_delay_tx=false; }
        if(tx->origin==COFFEE_ORIGIN_GENERATED) {
            if(s_expire) s_now+=5000001;
            if(s_timeout) return 0;
        }
        s_tx_locked=true;
        s_count_written=0;
        return 1;
    case COFFEE_WORKER_IO_TX_UNLOCK:
        assert(s_tx_locked); s_tx_locked=false;
        return 1;
    case COFFEE_WORKER_IO_TX_STATE: return 0;
    case COFFEE_WORKER_IO_RUNNING: return 1;
    case COFFEE_WORKER_IO_TX_WRITE: {
        assert(s_tx_locked);
        size_t n=tx->length;
        if(tx->origin==COFFEE_ORIGIN_GENERATED && s_partial) n=s_partial-s_count_written;
        assert(n<=tx->length);
        s_sent.insert(s_sent.end(),tx->bytes,tx->bytes+n);
        s_count_written+=n;
        return (int)n;
    }
    case COFFEE_WORKER_IO_TX_RAW:
        assert(s_tx_locked && tx->origin==COFFEE_ORIGIN_MIRRORED && tx->rx_us);
        return 1;
    case COFFEE_WORKER_IO_TX_CONTROL:
        if (s_timeout && event && event->injection) {
            assert(!s_tx_locked && !tx->count && tx->flags==COFFEE_CAPTURE_TX_STALLED);
            assert((event->timing_flags & COFFEE_TIMING_TX_LOCK_WAIT) &&
                   !(event->timing_flags & COFFEE_TIMING_TX_ENQUEUE));
            return 1;
        }
        assert(s_tx_locked && tx->count==s_count_written && event);
        assert((event->timing_flags & COFFEE_TIMING_TX_LOCK_WAIT) &&
               (event->timing_flags & COFFEE_TIMING_TX_ENQUEUE));
        if (event->injection) {
            assert(event->frame_id && event->frame_id == s_boundary);
            assert(tx->flags==(s_partial ? COFFEE_CAPTURE_TX_STALLED : COFFEE_CAPTURE_COMPLETE));
        } else {
            s_boundary = event->frame_id;
            assert(event->timing_flags & COFFEE_TIMING_RULE_PROCESSED);
        }
        s_last=*event; ++s_frames; return 1;
    case COFFEE_WORKER_IO_TX_ENTER: state_lock();return 1;
    case COFFEE_WORKER_IO_TX_LEAVE: state_unlock();return 1;
    case COFFEE_WORKER_IO_PAUSE: assert(s_tx_locked);return 1;
    default:assert(false);return 0;
    }
}
/* INSERT_FRAME_IO */

// One real worker lease. Vary only the bytes returned by the UART driver.
static const uint8_t *s_input;
static size_t s_count, s_chunk;
static bool s_grant;
static int worker_io(unsigned, uint8_t op, coffee_uart_transfer_t *transfer) {
    switch (op) {
    case COFFEE_WORKER_IO_TAKE:
        if (!s_grant) return 0;
        s_grant=false;
        return 1;
    case COFFEE_WORKER_IO_START: return COFFEE_WORKER_IO_COMMITTED;
    case COFFEE_WORKER_IO_STOP: return !s_count || s_fault;
    case COFFEE_WORKER_IO_WAIT: return COFFEE_WORKER_IO_DATA;
    case COFFEE_WORKER_IO_POLL: return COFFEE_WORKER_IO_IDLE;
    case COFFEE_WORKER_IO_STEAM: return coffee_data_plane_steam_water_ready();
    case COFFEE_WORKER_IO_REFRESH: control_sync_owned_mask(); return 1;
    case COFFEE_WORKER_IO_TX_FAULT: s_fault=transfer->fault; return 1;
    case COFFEE_WORKER_IO_READ: {
        size_t n = s_count < s_chunk ? s_count : s_chunk;
        assert(n <= sizeof(transfer->bytes));
        memcpy(transfer->bytes,s_input,n);
        s_input+=n;
        s_count-=n;
        transfer->time_us=s_now;
        return n;
    }
    case COFFEE_WORKER_IO_SAMPLE:
    case COFFEE_WORKER_IO_ENTER:
    case COFFEE_WORKER_IO_LEAVE:
    case COFFEE_WORKER_IO_FINISH: return 1;
    default: assert(false);return 0;
    }
}
static void run(unsigned port, const uint8_t *bytes, size_t length, size_t chunk) {
    s_sent.clear(); s_frames=0;
    s_input=bytes; s_count=length; s_chunk=chunk; s_grant=true;
    s_fault=s_lost=0;
    state_lock();
    coffee_uart_run_reset_locked();
    state_unlock();
    coffee_test_uart_worker(port, worker_io, coffee_uart_frame_io,tx_io);
    state_lock();
    coffee_uart_traffic_snapshot_locked(&traffic);
    state_unlock();
    s_lost=traffic.abandoned_bytes;
    assert(traffic.tx_fifo_bytes[port]==s_sent.size());
    assert(!traffic.tx_fifo_bytes[1-port]);
    assert(!s_tx_locked);
    assert(!s_mutex && !s_count);
}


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
    s_brew_observations.publish_telemetry_input_locked(s_brew_input, 0);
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
    run(direction, bytes, descriptor->length, 1);
    assert(!s_fault && !s_lost);
    assert(s_sent.size()==descriptor->length);
    assert(coffee_builtin_frame_validate(id,s_sent.data(),s_sent.size()));
    if (coffee_control_inspect(&s_core).water_active) assert(s_frames==1);
}
static void boundary_writes() {
    coffee_control_core_init(&s_core);
    assert(coffee_control_open(&s_core,"inject","runtime","profile",1,s_now,5000) == COFFEE_CONTROL_OK);
    auto &ledger = coffee_uart.control_ledger;
    assert(coffee_control_request_ledger_reset(&ledger,"inject"));
    coffee_control_plan_t plan={};
    const auto id=COFFEE_BUILTIN_FRAME_LCC_COMMAND;
    const auto *f=coffee_builtin_frame_descriptor(id);
    plan.enabled[0]=true;
    auto &d=plan.descriptors[0];
    d={f->length, f->header, f->checksum_start, f->checksum_end,
       f->checksum_offset, f->checksum_mask, f->hold_us, {}};
    memcpy(d.editable_mask,f->editable_mask,f->length);
    assert(coffee_control_publish(&s_core,"inject",&plan,0,s_now,nullptr)==COFFEE_CONTROL_OK);
    control_sync_owned_mask();
    uint8_t stock[5]={}, command[5]={}, input[8]={0x13,0x24,0x35};
    uint8_t payload[3]={1,2,3}, fingerprint[32]={};
    assert(coffee_builtin_frame_make(id,payload,3,stock));
    payload[0]=4;
    assert(coffee_builtin_frame_make(id,payload,3,command));
    memcpy(input+3,stock,5);
    for (unsigned request=1;request<=4;++request) {
        coffee_control_request_receipt_t *receipt=nullptr;
        assert(coffee_control_request_begin(&ledger,"inject",2,request,fingerprint,&receipt)
            == COFFEE_CONTROL_REQUEST_NEW);
        assert(coffee_control_inject(&s_core,"inject",COFFEE_DIR_LCC_TO_GICAR,
            command,5,request,s_now,100)==COFFEE_CONTROL_OK);
        s_partial=request==2 ? 2 : 0;
        s_timeout=request==3;
        s_expire=request==4;
        s_boundary=0;
        run(0,input,sizeof(input),request==1 ? 1 : sizeof(input));
        const size_t n=s_expire || s_timeout ? 0 : s_partial ? s_partial : 5;
        assert(s_sent.size()==sizeof(input)+n);
        if (!s_expire && !s_timeout) {
            assert(traffic.generated_command_count==1);
            assert(traffic.generated_bytes_requested[0]==5);
            assert(traffic.generated_bytes_enqueued[0]==n);
        }
        assert(traffic.rx_to_tx_fifo[0].incomplete==(s_timeout || s_partial || s_expire ? 1u : 0u));
        assert(!memcmp(s_sent.data(),input,sizeof(input)));
        assert(!memcmp(s_sent.data()+sizeof(input),command,n));
        assert(s_boundary && receipt->boundary_frame_id==s_boundary && receipt->bytes_enqueued==n);
        if (s_expire) {
            assert(!s_fault && !s_lost && receipt->state==7 && receipt->error==2);
        } else if (s_timeout) {
            assert(traffic.target_write_lock_timeouts==1 && s_fault==COFFEE_ERR_TX_STALLED && s_lost==5);
            assert(receipt->state==7 && receipt->error==4);
        } else if (s_partial) {
            assert(s_fault==COFFEE_ERR_TX_STALLED && s_lost==3);
            assert(receipt->state==6 && receipt->error==4);
        } else {
            assert(!s_fault && !s_lost && receipt->state==5 && !receipt->error);
        }
    }
}
int main() {
    coffee_control_core_init(&s_core);
    coffee_uart.control_lock=&s_lock;
    s_pump.state.worker_available=1;
    s_pump.state.desired_valid=s_pump.state.acknowledged_valid=1;
    s_pump.state.desired_percent=s_pump.state.acknowledged_percent=61;
    assert(coffee_pump_strength_update_steam_mode(&s_pump.state, true));
    const auto steam_target_generation = s_pump.state.desired_generation;
    fresh();
    // No Python session, brew/steam PID owner or manual plan is installed.
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    assert((s_sent[1]&0x20)==0 && (s_last.original[1]&0x20)!=0);
    assert(s_pump.state.desired_percent==100);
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
    assert((s_sent[2]&0x30)==0 && s_pump.state.desired_percent==100);
    assert(s_pump.state.desired_generation==steam_target_generation);
    // Stale telemetry must revoke the UART lease while leaving the target set.
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    s_now+=600000;
    send(COFFEE_DIR_GICAR_TO_LCC, true);
    assert(!coffee_control_inspect(&s_core).water_active && s_pump.state.desired_percent==100);
    fresh();
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x30)==0x10 && s_pump.state.desired_percent==100);
    // A worker failure invalidates both output and button interception.
    s_pump.state.worker_available=0;
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x30)==0 && !coffee_control_inspect(&s_core).water_active);
    s_pump.state.worker_available=1;
    s_brew_input.steam_mode=0;
    coffee_pump_strength_update_steam_mode(&s_pump.state, false);
    s_brew_observations.publish_telemetry_input_locked(s_brew_input, 0);
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    assert((s_sent[1]&0x20)!=0); // Ordinary hot-water remains stock.
    // Reenter with a preexisting explicit pump owner: it wins admission.
    fresh();
    assert(coffee_pump_strength_update_steam_mode(&s_pump.state, true));
    s_pump.state.active_override=1;
    send(COFFEE_DIR_GICAR_TO_LCC,true);
    assert((s_sent[1]&0x20)!=0 && !coffee_control_inspect(&s_core).water_active);
    s_pump.state.active_override=0;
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
    coffee_pump_strength_update_steam_mode(&s_pump.state, false);
    s_brew_observations.publish_telemetry_input_locked(s_brew_input, 0);
    send(COFFEE_DIR_LCC_TO_GICAR);
    assert((s_sent[2]&0x30)==0 && !coffee_control_inspect(&s_core).water_active);
    assert(s_pump.state.desired_percent==100);
    boundary_writes();
    std::puts("PASS production steam water framing, UART routing and cleanup");
}
