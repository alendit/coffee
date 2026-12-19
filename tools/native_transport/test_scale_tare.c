// Exercise the actual ring admission, hardware write, transport acknowledgment
// and observation adapters. Only the queue, radio, clock and event sink are local.
#include "scale_manager.h"
#include "bookoo_scale_lifecycle.h"
#include <assert.h>
#include <string.h>

typedef struct { uint8_t type, val[6]; } ble_addr_t;
#include "bookoo_scale_discovery.h"
enum { REQUEST_TARE = 1 };
typedef struct { uint8_t kind; bool shot_start_tare; uint32_t tare_id, acknowledge_tare_id; } owner_request_t;
#include "scale_session.h"
void coffee_scale_publish(const coffee_scale_snapshot_t *, coffee_scale_snapshot_t *);
static ble_addr_t connected_device = {1, {1,2,3,4,5,6}};
static bool locked, full;
static owner_request_t queued, *request_queue = &queued;
static int write_result;
static uint8_t reasons[40];
static unsigned count;
#define portENTER_CRITICAL(mux) do { assert(!locked); locked = true; } while (0)
#define portEXIT_CRITICAL(mux) do { assert(locked); locked = false; } while (0)
enum { pdTRUE = 1, ESP_ERR_INVALID_STATE = 80, BLE_HS_ETIMEOUT = 81,
       TARE_VERIFIED = COFFEE_SCALE_TARE_VERIFIED,
       TARE_TRANSPORT_COMPLETE = COFFEE_SCALE_TARE_TRANSPORT_COMPLETE };
static int xQueueSend(owner_request_t *out, const owner_request_t *in, int wait) {
    assert(locked && !wait);
    if (full) return 0;
    *out = *in;
    return pdTRUE;
}
static bool sensor_locked;
void coffee_slot_lock(bool enter) {
    assert(!locked && sensor_locked != enter);
    sensor_locked = enter;
}
uint8_t coffee_wake_phase(void) { assert(!locked && !sensor_locked); return 0; }
bool coffee_wake_ready(void) { return false; }
void coffee_wake_give(void) { assert(false); }
void coffee_wake_take(int32_t timeout) { (void)timeout; assert(false); }
bool coffee_sensor_send_scale(const coffee_shot_scale_event_t *event, uint32_t *depth) {
    assert(!locked && !sensor_locked && event->generation == 3 && event->scale_sequence >= 10);
    assert(event->address_type == 1 && event->count == 1 && event->received_us);
    assert(event->request_id && count < sizeof(reasons));
    assert(!memcmp(event->address, connected_device.val, 6));
    if (event->reason == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN) assert(event->detail_status);
    assert(event->kind == COFFEE_SHOT_SCALE_QUALITY);
    assert(event->quality_flags == (event->reason == COFFEE_SHOT_SCALE_REASON_TARE_REQUEST
        ? 0 : COFFEE_SHOT_SCALE_QUALITY_TARE));
    reasons[count++] = event->reason;
    *depth = count;
    return true;
}
extern bool coffee_data_plane_scale_event(const coffee_shot_scale_event_t *);
static int startup(uint8_t command, coffee_radio_turn_t *turn) {
    (void)command;
    (void)turn;
    assert(false);
    return -1;
}
static int service(uint8_t command, coffee_radio_turn_t *turn,
                   coffee_scale_raw_frame_t *batch, const coffee_shot_scale_event_t *event) {
    assert(!locked && !batch);
    if (command == COFFEE_RADIO_CLOCK) return 0;
    if (command == COFFEE_RADIO_RECORD) return coffee_data_plane_scale_event(event);
    assert(command == COFFEE_RADIO_WRITE_TARE && count &&
           reasons[count-1] == COFFEE_SHOT_SCALE_REASON_TARE_SUBMITTED);
    assert(turn->link.value == 9 && turn->link.connection == 7 && turn->link.generation == 3);
    const uint8_t plain[] = {3,10,1,0,0,8};
    assert(!memcmp(turn->payload, plain, sizeof(plain)));
    return write_result;
}

extern void coffee_scale_host_tare(const coffee_radio_driver_t *, coffee_radio_turn_t *, int);
static void drive(int loss) {
    const coffee_radio_driver_t driver = { .startup = startup, .service = service };
    coffee_radio_turn_t turn = {
        .automatic = queued.shot_start_tare, .link.request_id = queued.tare_id,
        .now_us = loss ? 6000 : 1001, .config.invalid_state = ESP_ERR_INVALID_STATE,
    };
    coffee_scale_host_tare(&driver, &turn, loss);
}

#include "coffee_ble_tare.inc.h"
#include "coffee_ble_publication.inc.h"
extern bool coffee_scale_observe_tare(const coffee_scale_snapshot_t *,
    uint64_t, coffee_shot_scale_event_t *);

static void observe(const coffee_scale_snapshot_t *sample, uint64_t now) {
    coffee_shot_scale_event_t event;
    if (coffee_scale_observe_tare(sample, now, &event)) {
        assert(coffee_data_plane_scale_event(&event));
    }
}

static coffee_tare_view_t read_tare(void) {
    coffee_tare_view_t out;
    portENTER_CRITICAL(&owner_mux);
    assert(coffee_tare_step(COFFEE_TARE_CMD_READ, NULL, &out));
    portEXIT_CRITICAL(&owner_mux);
    return out;
}

static int admit(uint32_t acknowledge, bool automatic) {
    coffee_tare_view_t out;
    portENTER_CRITICAL(&owner_mux);
    int status = coffee_scale_admit_tare_locked(acknowledge, 1000, automatic, &out);
    portEXIT_CRITICAL(&owner_mux);
    if (!automatic && status == TARE_ACCEPTED)
        tare_quality(&out, COFFEE_SHOT_SCALE_REASON_TARE_REQUEST, 1000, (int32_t)out.acknowledged);
    return status;
}

extern bool coffee_scale_tare_reply(const coffee_radio_link_t *, coffee_shot_scale_event_t *);
static void tare_write_receipt(const coffee_radio_link_t *link) {
    coffee_shot_scale_event_t event;
    if (coffee_scale_tare_reply(link, &event)) assert(coffee_data_plane_scale_event(&event));
}

static void deliver(uint64_t received, int result) {
    tare_write_receipt(&(coffee_radio_link_t){
        .connection = 7, .generation = 3, .received_us = received, .status = result,
    });
}

int main(void) {
    assert(admit(0, false) == TARE_OFFLINE);
    assert(coffee_scale_configure_locked(&connected_device));
    scale_connect_as(7, 3);
    coffee_scale_handles_locked(&(coffee_radio_handles_t){ .command = 9 });
    coffee_scale_snapshot_t reading = { .valid = true, .generation = 3, .sequence = 10 };
    coffee_scale_snapshot_t visible;
    coffee_scale_publish(&reading, &visible);
    assert(visible.valid && visible.sequence == 10);
    uint32_t probe;
    assert(coffee_scale_probe_request_locked(COFFEE_SCALE_DIAG_PROBE_MTU, true, &probe));
    coffee_scale_probe_commit_locked(COFFEE_SCALE_DIAG_PROBE_MTU, probe);
    assert(admit(0, false) == TARE_PROBING && read_tare().id == 0);
    coffee_scale_probe_reject_locked(probe, 93);
    assert(admit(1, false) == TARE_REFUSED);
    full = true;
    assert(admit(0, false) == TARE_FULL && read_tare().id == 0);
    full = false;
    assert(admit(0, true) == TARE_ACCEPTED && queued.tare_id == 1);
    assert(admit(1, true) == TARE_REFUSED);
    drive(0);
    assert(count == 2 && reasons[0] == COFFEE_SHOT_SCALE_REASON_TARE_REQUEST);
    coffee_scale_snapshot_t sample = { .valid = true, .generation = 3,
        .sequence = 12, .received_us = 2001 };
    observe(&sample, 2001);
    assert(count == 2 && read_tare().state == COFFEE_SCALE_TARE_SUBMITTED);
    reading.sequence = 11;
    coffee_scale_publish(&reading, &visible);
    assert(visible.valid && visible.sequence == 11);
    tare_write_receipt(&(coffee_radio_link_t){
        .connection = 7, .generation = 2, .received_us = 1999, .status = 0,
    });
    assert(count == 2 && read_tare().state == COFFEE_SCALE_TARE_SUBMITTED);
    deliver(2000, 0);
    assert(read_tare().deadline_us == 2502000 && read_tare().sequence == 11);
    assert(count == 3 && reasons[2] == COFFEE_SHOT_SCALE_REASON_TARE_TRANSPORT_COMPLETE);
    assert(admit(1, false) == TARE_REFUSED);
    for (unsigned i = 0; i < 5; ++i) {
        coffee_scale_snapshot_t stale = sample;
        if (i == 0) stale.valid = false;
        if (i == 1) stale.generation++;
        if (i == 2) stale.sequence--;
        if (i == 3) stale.received_us--;
        if (i == 4) stale.decoded.weight_cg = 1;
        observe(&stale, 2001);
        assert(count == 3 && read_tare().pending);
    }
    observe(&sample, 2001);
    drive(44);
    assert(count == 4 && reasons[3] == COFFEE_SHOT_SCALE_REASON_TARE_VERIFIED);
    assert(!read_tare().pending && read_tare().deadline_us == UINT64_MAX);
    assert(admit(0, false) == TARE_REFUSED);
    full = true;
    assert(admit(1, false) == TARE_FULL && read_tare().state == COFFEE_SCALE_TARE_VERIFIED);
    full = false;
    assert(admit(1, false) == TARE_ACCEPTED && queued.acknowledge_tare_id == 1);
    drive(0);
    deliver(2000, 0);
    sample.valid = false;
    observe(&sample, 2501999);
    assert(read_tare().pending);
    observe(&sample, 2502000);
    assert(!read_tare().pending && read_tare().result == BLE_HS_ETIMEOUT);
    for (unsigned stage = 0; stage < 5; ++stage) {
        uint32_t ticket = read_tare().id;
        assert(admit(0, true) == TARE_ACCEPTED && queued.acknowledge_tare_id == ticket);
        write_result = stage == 3 ? 77 : 0;
        if (stage) drive(0);
        if (stage == 2 || stage == 4) deliver(2000, stage == 4 ? 77 : 0);
        drive(66);
        unsigned end = count;
        drive(90);
        deliver(2001, 0);
        assert(count == end && reasons[count-1] == COFFEE_SHOT_SCALE_REASON_TARE_UNKNOWN);
        assert(read_tare().result == (stage >= 3 ? 77 : 66));
        assert(admit(ticket, false) == TARE_REFUSED);
    }
    assert(admit(0, true) == TARE_ACCEPTED);
    drive(0);
    // A GAP disconnect can arrive after the queue snapshot.
    assert(coffee_scale_fence_locked(7, 3));
    deliver(2002, 0);
    assert(read_tare().state == COFFEE_SCALE_TARE_SUBMITTED);
}
