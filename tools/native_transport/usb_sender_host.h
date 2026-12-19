// Lower-level producer boundary for fault injection in host tests.
extern "C" {
bool coffee_data_plane_usb_ota_poc_receive_begin(
    uint32_t size_bytes, const char *sha256, const char *release_id,
    bool machine_off, bool fail_candidate_boot,
    uint8_t **buffer, uint32_t *lease,
    uint8_t *target_slot, uint32_t *generation);
bool coffee_data_plane_usb_ota_poc_receive_write(
    uint32_t lease, uint32_t length, uint32_t *received_bytes);
bool coffee_data_plane_usb_ota_poc_receive_finish(
    uint32_t lease, coffee_usb_ota_poc_receive_stats_t *stats,
    coffee_usb_ota_poc_record_t *record);
bool coffee_data_plane_usb_ota_poc_receive_abort(uint32_t lease);
}
