// USB driver substitutions for the synchronous transfer through the real
// sender, queue, storage task, slot hash and durable record handoff.
enum LinkFault {
    BOTH, CDC_ONLY, SERIAL_ONLY, NO_LINK, DROP_CDC, DROP_SERIAL, STALL_CDC,
    STALL_SERIAL, SHORT_INPUT, BAD_WRITE, DROP_ACK, BAD_SYNC, LATE_OPEN, REJECT_ABORT,
};
static struct {
    LinkFault fault;
    std::vector<uint8_t> image;
    std::string cdc, serial;
    size_t cursor;
    unsigned cdc_checks, serial_checks, writes, flushes, polls, pauses, serial_writes;
} wire;

extern "C" uint64_t coffee_usb_clock_ms() { return s_clock_us / 1000; }
extern "C" void coffee_usb_yield() { assert(false); }
extern "C" void coffee_usb_poll() { ++wire.polls; }
extern "C" void coffee_usb_pause() {
    assert(!s_lock && ++wire.pauses < 100);
    s_clock_us += 250000;
}
extern "C" uint32_t coffee_usb_ring(uint8_t *bytes, uint32_t length) {
    assert(!s_lock && !s_free_calls && opened == 1);
    const size_t available = wire.image.size() - (wire.fault == SHORT_INPUT ? 1 : 0);
    const size_t count = std::min<size_t>(257, std::min<size_t>(length, available - wire.cursor));
    memcpy(bytes, wire.image.data() + wire.cursor, count);
    wire.cursor += count;
    return static_cast<uint32_t>(count);
}
extern "C" bool coffee_usb_cdc_connected() {
    if (wire.fault == REJECT_ABORT) {
        refuse_send = true;
        return false;
    }
    ++wire.cdc_checks;
    return wire.fault != NO_LINK && wire.fault != SERIAL_ONLY &&
           !(wire.fault == DROP_CDC && wire.cdc_checks == 2);
}
extern "C" bool coffee_usb_serial_connected() {
    if (wire.fault == REJECT_ABORT) return false;
    ++wire.serial_checks;
    return wire.fault != NO_LINK && wire.fault != CDC_ONLY &&
           !(wire.fault == DROP_SERIAL && wire.serial_checks == 2);
}
static uint32_t wire_write(std::string &out, const uint8_t *bytes, uint32_t length) {
    assert(!s_lock && !s_free_calls && length);
    // Inspect the storage result when the first byte of each event leaves.
    if (out.empty() || out.back() == '\n') {
        assert(s_usb_ota_poc_receive_hash.bytes.size() == wire.cursor);
        assert(!wire.cursor || !memcmp(wire.image.data(), s_usb_ota_poc_receive_hash.bytes.data(),
                       wire.cursor));
    }
    const auto count = std::min<uint32_t>(length, 7);
    out.append(reinterpret_cast<const char *>(bytes), count);
    return count;
}
extern "C" uint32_t coffee_usb_cdc_write(const uint8_t *bytes, uint32_t length) {
    if (++wire.writes == 1 || wire.fault == STALL_CDC ||
        (wire.fault == DROP_ACK && wire.cursor)) return 0;
    return wire_write(wire.cdc, bytes, length);
}
extern "C" void coffee_usb_cdc_flush() { ++wire.flushes; }
extern "C" void coffee_usb_cdc_poll() { ++wire.polls; }
extern "C" uint32_t coffee_usb_serial_write(const uint8_t *bytes, uint32_t length, uint32_t ms) {
    assert(ms == 10);
    if (++wire.serial_writes == 1 || wire.fault == STALL_SERIAL) return 0;
    return wire_write(wire.serial, bytes, length);
}

static void test_wire() {
    const std::string ready =
        "COFFEE_OTA_EVENT:READY:{\"size\":8209,\"block_bytes\":8192,\"target_slot\":1,\"generation\":2}\n";
    const std::string first = "COFFEE_OTA_EVENT:ACK:{\"received\":8192}\n";
    const std::string events = ready + first + "COFFEE_OTA_EVENT:ACK:{\"received\":8209}\n";
    auto attempt = [&](LinkFault fault, uint8_t expected) {
        prepare();
        wire = {};
        wire.fault = fault;
        wire.image.resize(8209);
        for (size_t i = 0; i < wire.image.size(); ++i)
            wire.image[i] = static_cast<uint8_t>(i % 251);
        uint8_t digest[32];
        fake_digest(wire.image.data(), wire.image.size(), digest);
        char sha[65] = {};
        for (size_t i = 0; i < 32; ++i) snprintf(sha + 2 * i, 3, "%02x", digest[i]);
        coffee_usb_ota_poc_receive_stats_t stats = {};
        coffee_usb_ota_poc_record_t record = {};
        uint64_t elapsed = 0;
        s_fail_short_write = fault == BAD_WRITE;
        s_fail_sync = fault == BAD_SYNC;
        delay_send = fault == LATE_OPEN;
        assert(coffee_usb_transfer(wire.image.size(), sha, kCandidateRelease, false,
                                   &stats, &record, &elapsed) == expected);
        if (fault == REJECT_ABORT) {
            // The caller has returned, but storage still owns the file and
            // PSRAM. On queue recovery another client can retire this exact
            // lease before requesting any new allocation.
            assert(refuse_send && !s_free_calls && s_usb_ota_poc_receive_file);
            assert(!begin(wire.image.size(), sha, true));
            assert(!s_free_calls && s_usb_ota_poc_receive_file);
            refuse_send = false;
            psram_available = false;
            assert(!begin(wire.image.size(), sha, true));
            psram_available = true;
        }
        assert(!coffee_update_busy() && s_free_calls == 1);
        assert(!hash_initialized && !s_usb_ota_poc_receive_file);
        if (expected != COFFEE_WIRE_OK) {
            assert(current_slots().state == COFFEE_USB_OTA_POC_GOOD);
            if (expected == COFFEE_WIRE_READY_FAILED || expected == COFFEE_WIRE_START_FAILED)
                assert(!wire.cursor && !s_write_calls);
            return;
        }
        assert(wire.cdc == (fault == SERIAL_ONLY ? "" : events));
        assert(wire.serial == (fault == CDC_ONLY ? "" : events));
        if (fault != SERIAL_ONLY) assert(wire.flushes + 1 == wire.writes && wire.polls == 1);
        assert(wire.pauses == (fault == BOTH ? 2u : 1u));
        assert(record.state == COFFEE_USB_OTA_POC_READY && record.generation == 3);
        assert(stats.bulk_read_calls == 2 && stats.bulk_bytes_read == wire.image.size());
        assert(stats.bulk_read_us && stats.ack_emit_us && elapsed > stats.bulk_read_us);
        assert(!stats.usb_poll_count && !stats.usb_yield_count);
    };
    for (auto link : {BOTH, SERIAL_ONLY, CDC_ONLY}) attempt(link, COFFEE_WIRE_OK);
    for (auto fault : {NO_LINK, DROP_CDC, DROP_SERIAL, STALL_CDC, STALL_SERIAL})
        attempt(fault, COFFEE_WIRE_READY_FAILED);
    assert(wire.pauses == 5);
    attempt(SHORT_INPUT, COFFEE_WIRE_TIMEOUT);
    assert(wire.cdc == ready + first && wire.serial == wire.cdc);
    attempt(BAD_WRITE, COFFEE_WIRE_WRITE_FAILED);
    assert(wire.cdc == ready && wire.serial == ready);
    attempt(DROP_ACK, COFFEE_WIRE_ACK_FAILED);
    assert(wire.cursor == 8192 && wire.cdc == ready && wire.serial == ready);
    attempt(BAD_SYNC, COFFEE_WIRE_FINISH_FAILED);
    assert(wire.cdc == events && wire.serial == events);
    attempt(LATE_OPEN, COFFEE_WIRE_START_FAILED);
    attempt(REJECT_ABORT, COFFEE_WIRE_READY_FAILED);
}
