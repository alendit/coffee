/* Drive the same connection owner and callback table used by FreeRTOS.
 * Operations return asynchronously through the manager's callback queue. */
#include "scale_manager.h"
#include <assert.h>
#include <string.h>
#include "scale_host.h"

enum { EARLY, LOCAL, PEER, EXPIRED, FAILED, DISCONNECTED };
static unsigned scenario, waits, cursor, stages, retries, probes, ready;
static coffee_radio_handles_t seen;

enum { DONE = 14, ALREADY = 15, TIMEOUT = 16, BROKEN = 17 };
static unsigned timers, tares;
static const struct {
    uint8_t kind, subkind;
    coffee_radio_link_t link;
} responses[] = {
    { .link = { .kind = COFFEE_RADIO_LINK_BEGIN } },
    { .kind = COFFEE_RADIO_RX_SETUP,
      .link = { .mtu = 64 } },
    { .kind = COFFEE_RADIO_RX_SERVICE,
      .link = { .uuid = 1, .start = 6, .end = 24 } },
    { .kind = COFFEE_RADIO_RX_SERVICE,
      .link = { .status = DONE } },
    { .kind = COFFEE_RADIO_RX_CHARACTERISTIC,
      .link = { .uuid = 2,
                .properties = 16, .definition = 8, .value = 9 } },
    { .kind = COFFEE_RADIO_RX_CHARACTERISTIC,
      .link = { .uuid = 3,
                .properties = 24, .definition = 15, .value = 16 } },
    { .kind = COFFEE_RADIO_RX_CHARACTERISTIC,
      .link = { .status = DONE } },
    { .kind = COFFEE_RADIO_RX_DESCRIPTOR,
      .link = { .source = 9, .uuid = 4, .value = 10 } },
    { .kind = COFFEE_RADIO_RX_DESCRIPTOR,
      .link = { .status = DONE } },
    { .kind = COFFEE_RADIO_RX_WRITE, .subkind = COFFEE_RADIO_SUBSCRIBE_WRITE },
    { .link = { .kind = COFFEE_RADIO_PROBE_BEGIN, .request_id = 11 } },
    { .kind = COFFEE_RADIO_RX_DESCRIPTOR, .subkind = COFFEE_RADIO_PROBE_DESC,
      .link = { .source = 16,
                .uuid = 4, .value = 17, .request_id = 11 } },
    { .kind = COFFEE_RADIO_RX_DESCRIPTOR, .subkind = COFFEE_RADIO_PROBE_DESC,
      .link = { .status = DONE, .request_id = 11 } },
    { .kind = COFFEE_RADIO_RX_WRITE, .subkind = COFFEE_RADIO_PROBE_WRITE,
      .link = { .request_id = 11 } },
};

static int exchange(void *ctx, uint16_t conn, uint32_t generation) {
    assert(!ctx && conn == 8 && generation == 42 && stages++ == 0);
    return scenario == PEER || scenario == EXPIRED ? ALREADY : 0;
}
static int discover(void *ctx, uint16_t conn, uint32_t generation) {
    assert(!ctx && conn == 8 && generation == 42);
    assert(stages == (scenario != EARLY));
    stages = 2;
    return scenario == FAILED ? BROKEN : 0;
}
static int characteristics(void *ctx, uint16_t conn, uint32_t generation,
                           uint16_t start, uint16_t end) {
    assert(!ctx && conn == 8 && generation == 42 && stages++ == 2);
    assert(start == 6 && end == 24);
    return 0;
}
static int descriptors(void *ctx, uint16_t conn, uint32_t generation,
                       uint16_t start, uint16_t end, uint32_t id) {
    assert(!ctx && conn == 8 && generation == 42);
    if (id) assert(id == 11 && start == 16 && end == 24 && stages++ == 5);
    else assert(start == 9 && end == 14 && stages++ == 3);
    return 0;
}
static int subscribe(void *ctx, uint16_t conn, uint32_t generation,
                     uint16_t handle, uint32_t id) {
    assert(!ctx && conn == 8 && generation == 42);
    if (id) assert(id == 11 && handle == 17 && stages++ == 6);
    else assert(handle == 10 && stages++ == 4);
    return 0;
}

static int startup(uint8_t command, coffee_radio_turn_t *turn) {
    switch (command) {
    case COFFEE_RADIO_BEGIN:
        turn->config = (coffee_radio_config_t){
            .timeout_us = 5000, .timeout = TIMEOUT, .invalid = -1,
            .already = ALREADY, .done = DONE, .cid = 4,
            .notify_flag = 16, .write_flag = 8,
            .service = 1, .notify = 2, .command = 3, .cccd = 4,
        };
        return 1;
    case COFFEE_RADIO_FENCE:
        turn->now_us = 101;
        return 0;
    case COFFEE_RADIO_PARK: assert(false); return -1;
    default: return 0;
    }
}

static int service(uint8_t command, coffee_radio_turn_t *turn,
                   coffee_scale_raw_frame_t *batch,
                   const coffee_shot_scale_event_t *event) {
    (void)batch;
    (void)event;
    switch (command) {
    case COFFEE_RADIO_DEADLINES:
        turn->now_us = waits < 2 ? 10000 : 15000;
        memset(turn->deadlines, 0xff, sizeof(turn->deadlines));
        return 0;
    case COFFEE_RADIO_WAIT:
        assert(turn->wait_ms == (waits == 1 && scenario == EXPIRED ? 5 : UINT32_MAX));
        return ++waits <= 2 ? 0 : -1;
    case COFFEE_RADIO_TIMER_REPLY:
        assert(turn->link.received_us == 12004 && turn->link.status == BROKEN);
        ++timers;
        return 0;
    case COFFEE_RADIO_TARE_REPLY:
        assert(turn->link.received_us == 12005 && turn->link.status == 0);
        ++tares;
        return 0;
    case COFFEE_RADIO_CALLBACK:
        turn->source = (coffee_radio_source_t){
            .connection = 8, .generation = 42, .connected = true,
            .channel = 4, .peer_mtu = 64,
        };
        if (waits == 2 && scenario == LOCAL) {
            unsigned index = cursor - sizeof(responses)/sizeof(responses[0]);
            if (index >= 6) return 0;
            ++cursor;
            turn->source.kind = COFFEE_RADIO_RX_WRITE;
            turn->source.subkind = index % 2 ? COFFEE_RADIO_TARE_WRITE :
                COFFEE_RADIO_TIMER_RECEIPT;
            turn->source.disconnecting = index == 2;
            turn->source.connected = index != 3;
            turn->link = (coffee_radio_link_t){
                .generation = index == 0 ? 41 : 42, .connection = index == 1 ? 7 : 8,
                .received_us = 12000 + index, .status = index == 4 ? BROKEN : 0,
            };
            return 1;
        }
        if (waits != 1 || retries || cursor == sizeof(responses)/sizeof(responses[0])) return 0;
        if (cursor && scenario == EXPIRED) {
            if (cursor > 2) return 0;
            turn->source.kind = COFFEE_RADIO_RX_PEER;
            if (cursor++ == 1) turn->source.channel = 5;
            else turn->source.peer_mtu = 65;
            turn->link = (coffee_radio_link_t){
                .connection = 8, .generation = 42, .mtu = 64, .observed_us = 10100,
            };
            return 1;
        }
        if (cursor && scenario == DISCONNECTED) {
            if (cursor++ > 1) return 0;
            turn->link.kind = COFFEE_RADIO_LINK_DISCONNECT;
            return 1;
        }
        turn->source.kind = responses[cursor].kind;
        turn->source.subkind = responses[cursor].subkind;
        turn->link = responses[cursor++].link;
        turn->source.probe = turn->link.request_id == 11;
        turn->link.connection = 8;
        turn->link.generation = 42;
        turn->link.observed_us = turn->link.received_us = 10100;
        if (scenario == EARLY && cursor == 1) {
            turn->link.mtu = 64;
            ++cursor;
        }
        if (scenario == PEER && cursor == 2) turn->source.kind = COFFEE_RADIO_RX_PEER;
        return 1;
    case COFFEE_RADIO_CLOCK:
        if (waits == 2) turn->now_us = 15000;
        return 0;
    case COFFEE_RADIO_HANDLES:
        seen = turn->handles;
        return 0;
    case COFFEE_RADIO_READY:
        assert(seen.mtu == 64 && seen.service_start == 6 && seen.service_end == 24);
        assert(seen.notify == 9 && seen.notify_end == 14 && seen.cccd == 10);
        assert(seen.command == 16 && stages == 5);
        assert(coffee_scale_notification_route(true, 8, seen.notify, 8, 9, true)
               == COFFEE_SCALE_GATT_NOTIFY_ACCEPTED);
        ++ready;
        return 0;
    case COFFEE_RADIO_RETRY:
        assert(turn->result == (scenario == EXPIRED ? TIMEOUT : BROKEN));
        ++retries;
        return 0;
    case COFFEE_RADIO_PROBE_RESULT:
        assert(ready == 1 && turn->result == 0 && turn->link.request_id == 11);
        assert(turn->handles.command_cccd == 17);
        ++probes;
        return 0;
    default: return 0;
    }
}

int main(void) {
    coffee_radio_driver_t driver = { .startup = startup, .service = service,
        .gatt = { NULL, exchange, discover, characteristics, descriptors, subscribe } };
    for (scenario = EARLY; scenario <= DISCONNECTED; ++scenario) {
        timers = tares = waits = cursor = stages = retries = ready = probes = 0;
        memset(&seen, 0, sizeof(seen));
        coffee_scale_lifecycle_reset_host();
        assert(coffee_scale_lifecycle_request_start_locked(100));
        coffee_scale_task(&driver);
        assert(timers == (scenario == LOCAL) && tares == (scenario == LOCAL));
        if (scenario <= PEER) {
            assert(!retries && ready == 1 && stages == 7 && probes == 3);
        } else {
            assert(!ready && !probes && retries == (scenario != DISCONNECTED));
            assert(stages == (scenario == FAILED ? 2 : 1));
        }
    }
    return 0;
}
