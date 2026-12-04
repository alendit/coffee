#include "coffee_text.h"
#include "py/obj.h"
#include "py/objarray.h"
#include "py/objstr.h"
#include "py/runtime.h"
#include "py/ringbuf.h"
#include "py/mphal.h"
#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "mphalport.h"
#include "usb_serial_jtag.h"
#include "shared/tinyusb/mp_usbd_cdc.h"
#if MICROPY_HW_ESP_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "coffee_usb_bulk_read.h"
#include "data_plane.h"

#define COFFEE_USB_MAX_READ_BYTES (64U * 1024U)
#define COFFEE_USB_MAX_TIMEOUT_MS 10000
#define COFFEE_USB_POC_TX_TIMEOUT_MS 1000U

static void coffee_usb_dict_store(mp_obj_t dict, qstr key, mp_obj_t value) {
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(key), value);
}

static size_t read_stdin_ring(void *context, uint8_t *destination,
                              size_t capacity) {
    (void)context;
    size_t available = ringbuf_avail(&stdin_ringbuf);
    size_t count = available < capacity ? available : capacity;
    if (count != 0 && ringbuf_get_bytes(&stdin_ringbuf, destination, count) != 0) {
        return 0;
    }
    return count;
}

static void poll_usb_stdin(void *context) {
    (void)context;
#if MICROPY_HW_ESP_USB_SERIAL_JTAG
    usb_serial_jtag_poll_rx();
#endif
#if MICROPY_HW_USB_CDC
    mp_usbd_cdc_poll_interfaces(0);
#endif
}

static void yield_usb_reader(void *context) {
    (void)context;
    MICROPY_EVENT_POLL_HOOK
}

static void yield_usb_poc_reader(void *context) {
    (void)context;
    vTaskDelay(1);
}

static uint64_t usb_reader_now_ms(void *context) {
    (void)context;
    return (uint64_t)esp_timer_get_time() / 1000U;
}

static const coffee_usb_bulk_read_ops_t s_usb_poc_reader_ops = {
    .context = NULL,
    .read_available = read_stdin_ring,
    .poll_usb = poll_usb_stdin,
    .yield = yield_usb_poc_reader,
    .now_ms = usb_reader_now_ms,
    .empty_polls_per_yield = 4,
};
static coffee_usb_bulk_read_stats_t s_usb_poc_bulk_read_stats = {};
static uint32_t s_usb_poc_bulk_read_calls;
static uint64_t s_usb_poc_bulk_read_us;
static uint64_t s_usb_poc_ack_emit_us;
static uint64_t s_usb_poc_profile_started_us;

static bool coffee_usb_copy_poc_id(mp_obj_t value, char output[65]) {
    size_t length = 0;
    const char *text = mp_obj_str_get_data(value, &length);
    if (length != 64U) return false;
    for (size_t i = 0; i < length; ++i) {
        const char c = text[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    memcpy(output, text, length);
    output[length] = '\0';
    return true;
}

static bool coffee_usb_poc_emit_cdc(const char *event, size_t length) {
#if MICROPY_HW_USB_CDC
    size_t offset = 0;
    const uint64_t started_ms = usb_reader_now_ms(NULL);
    if (!tud_cdc_connected()) return false;
    while (offset < length) {
        uint32_t available = tud_cdc_write_available();
        if (available != 0) {
            size_t count = length - offset;
            if (count > available) count = available;
            uint32_t written = tud_cdc_write(event + offset, (uint32_t)count);
            if (written != 0) {
                offset += written;
                tud_cdc_write_flush();
                continue;
            }
        }
        mp_usbd_task();
        vTaskDelay(1);
        if (usb_reader_now_ms(NULL) - started_ms >=
            COFFEE_USB_POC_TX_TIMEOUT_MS) {
            return false;
        }
    }
    return true;
#else
    (void)event;
    (void)length;
    return false;
#endif
}

static bool coffee_usb_poc_emit_serial_jtag(const char *event, size_t length) {
#if MICROPY_HW_ESP_USB_SERIAL_JTAG
    size_t offset = 0;
    const uint64_t started_ms = usb_reader_now_ms(NULL);
    if (!usb_serial_jtag_is_connected()) return false;
    while (offset < length) {
        int written = usb_serial_jtag_write_bytes(
            event + offset, length - offset, pdMS_TO_TICKS(10));
        if (written > 0) {
            offset += (size_t)written;
            continue;
        }
        vTaskDelay(1);
        if (usb_reader_now_ms(NULL) - started_ms >=
            COFFEE_USB_POC_TX_TIMEOUT_MS) {
            return false;
        }
    }
    return true;
#else
    (void)event;
    (void)length;
    return false;
#endif
}

static bool coffee_usb_poc_emit_event(const char *event, size_t length) {
    bool connected = false;
#if MICROPY_HW_USB_CDC
    if (tud_cdc_connected()) {
        connected = true;
        if (!coffee_usb_poc_emit_cdc(event, length)) return false;
    }
#endif
#if MICROPY_HW_ESP_USB_SERIAL_JTAG
    if (usb_serial_jtag_is_connected()) {
        connected = true;
        if (!coffee_usb_poc_emit_serial_jtag(event, length)) return false;
    }
#endif
    return connected;
}

static bool coffee_usb_poc_emit_ack(uint32_t received) {
    char event[80];
    coffee_text_t length_text = coffee_text_begin(event, sizeof(event));
    coffee_text_append(&length_text, "COFFEE_OTA_EVENT:ACK:{\"received\":");
    coffee_text_unsigned(&length_text, (unsigned long)received, 10, 0, 0);
    coffee_text_append(&length_text, "}\n");
    int length = (int)length_text.length;
    return length > 0 && (size_t)length < sizeof(event) &&
        coffee_usb_poc_emit_event(event, (size_t)length);
}

static mp_obj_t coffee_usb_ota_poc_receive(size_t n_args,
                                            const mp_obj_t *args) {
    (void)n_args;
    if (args[0] != mp_const_true) {
        mp_raise_ValueError(MP_ERROR_TEXT("confirm machine is off before USB OTA"));
    }
    if (mp_interrupt_char != -1) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("disable keyboard interrupts before USB payload"));
    }
    mp_int_t size = mp_obj_get_int(args[1]);
    char sha256[65], release_id[65];
    if (size <= 0 || size > COFFEE_USB_OTA_POC_MAIN_MAX_BYTES ||
        !coffee_usb_copy_poc_id(args[2], sha256) ||
        !coffee_usb_copy_poc_id(args[3], release_id) ||
        (args[4] != mp_const_true && args[4] != mp_const_false)) {
        mp_raise_ValueError(MP_ERROR_TEXT("invalid USB OTA POC image metadata"));
    }

    uint8_t *buffer = NULL;
    uint32_t lease = 0, generation = 0;
    uint8_t target_slot = 0;
    if (!coffee_data_plane_usb_ota_poc_receive_begin(
            (uint32_t)size, sha256, release_id, true,
            args[4] == mp_const_true, &buffer, &lease, &target_slot,
            &generation)) {
        if (lease != 0) (void)coffee_data_plane_usb_ota_poc_receive_abort(lease);
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("USB OTA POC receive could not start"));
    }

    char ready[128];
    coffee_text_t ready_length_text = coffee_text_begin(ready, sizeof(ready));
    coffee_text_append(&ready_length_text, "COFFEE_OTA_EVENT:READY:{\"size\":");
    coffee_text_unsigned(&ready_length_text, (unsigned long)size, 10, 0, 0);
    coffee_text_append(&ready_length_text, ",\"block_bytes\":");
    coffee_text_unsigned(&ready_length_text, (unsigned)COFFEE_USB_OTA_POC_BLOCK_BYTES, 10, 0, 0);
    coffee_text_append(&ready_length_text, ",\"target_slot\":");
    coffee_text_unsigned(&ready_length_text, (unsigned)target_slot, 10, 0, 0);
    coffee_text_append(&ready_length_text, ",\"generation\":");
    coffee_text_unsigned(&ready_length_text, (unsigned long)generation, 10, 0, 0);
    coffee_text_append(&ready_length_text, "}\n");
    int ready_length = (int)ready_length_text.length;
    if (ready_length <= 0 || (size_t)ready_length >= sizeof(ready) ||
        !coffee_usb_poc_emit_event(ready, (size_t)ready_length)) {
        (void)coffee_data_plane_usb_ota_poc_receive_abort(lease);
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("USB OTA POC READY event could not be sent"));
    }

    memset(&s_usb_poc_bulk_read_stats, 0,
           sizeof(s_usb_poc_bulk_read_stats));
    s_usb_poc_bulk_read_calls = 0;
    s_usb_poc_bulk_read_us = 0;
    s_usb_poc_ack_emit_us = 0;
    uint32_t offset = 0;
    const uint64_t receive_started_us = (uint64_t)esp_timer_get_time();
    while (offset < (uint32_t)size) {
        uint32_t length = (uint32_t)size - offset;
        if (length > COFFEE_USB_OTA_POC_BLOCK_BYTES) {
            length = COFFEE_USB_OTA_POC_BLOCK_BYTES;
        }
        s_usb_poc_profile_started_us = (uint64_t)esp_timer_get_time();
        ++s_usb_poc_bulk_read_calls;
        size_t received = coffee_usb_bulk_read(buffer, length,
            COFFEE_USB_MAX_TIMEOUT_MS, &s_usb_poc_reader_ops,
            &s_usb_poc_bulk_read_stats);
        s_usb_poc_bulk_read_us += (uint64_t)esp_timer_get_time() -
                                  s_usb_poc_profile_started_us;
        if (received != length) {
            (void)coffee_data_plane_usb_ota_poc_receive_abort(lease);
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("USB OTA POC payload timed out"));
        }
        uint32_t acknowledged = 0;
        if (!coffee_data_plane_usb_ota_poc_receive_write(
                lease, length, &acknowledged) ||
            acknowledged != offset + length) {
            (void)coffee_data_plane_usb_ota_poc_receive_abort(lease);
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("USB OTA POC storage write failed"));
        }
        offset = acknowledged;
        s_usb_poc_profile_started_us = (uint64_t)esp_timer_get_time();
        bool ack_sent = coffee_usb_poc_emit_ack(offset);
        s_usb_poc_ack_emit_us += (uint64_t)esp_timer_get_time() -
                                 s_usb_poc_profile_started_us;
        if (!ack_sent) {
            (void)coffee_data_plane_usb_ota_poc_receive_abort(lease);
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("USB OTA POC ACK could not be sent"));
        }
    }

    const uint64_t receive_elapsed_us =
        (uint64_t)esp_timer_get_time() - receive_started_us;
    coffee_usb_ota_poc_receive_stats_t stats = {0};
    coffee_usb_ota_poc_record_t record = {0};
    if (!coffee_data_plane_usb_ota_poc_receive_finish(
            lease, &stats, &record)) {
        (void)coffee_data_plane_usb_ota_poc_receive_abort(lease);
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("USB OTA POC final hash or sync failed"));
    }
    stats.bulk_read_us = s_usb_poc_bulk_read_us;
    stats.bulk_bytes_read = s_usb_poc_bulk_read_stats.bytes_read;
    stats.bulk_read_calls = s_usb_poc_bulk_read_calls;
    stats.usb_poll_count = s_usb_poc_bulk_read_stats.poll_count;
    stats.usb_yield_count = s_usb_poc_bulk_read_stats.yield_count;
    stats.ack_emit_us = s_usb_poc_ack_emit_us;
    mp_obj_t result = mp_obj_new_dict(0);
    coffee_usb_dict_store(result, MP_QSTR_state, mp_obj_new_str("READY", 5));
    coffee_usb_dict_store(result, MP_QSTR_generation,
               mp_obj_new_int_from_uint(record.generation));
    coffee_usb_dict_store(result, MP_QSTR_good_slot, mp_obj_new_int(record.good_slot));
    coffee_usb_dict_store(result, MP_QSTR_target_slot, mp_obj_new_int(stats.slot));
    coffee_usb_dict_store(result, MP_QSTR_size, mp_obj_new_int_from_uint(stats.bytes_received));
    coffee_usb_dict_store(result, MP_QSTR_block_bytes,
               mp_obj_new_int_from_uint(stats.block_bytes));
    coffee_usb_dict_store(result, MP_QSTR_write_total_us,
               mp_obj_new_int_from_ull(stats.write_total_us));
    coffee_usb_dict_store(result, MP_QSTR_fwrite_us,
               mp_obj_new_int_from_ull(stats.fwrite_us));
    coffee_usb_dict_store(result, MP_QSTR_sha_update_us,
               mp_obj_new_int_from_ull(stats.sha_update_us));
    coffee_usb_dict_store(result, MP_QSTR_storage_wait_us,
               mp_obj_new_int_from_ull(stats.storage_wait_us));
    coffee_usb_dict_store(result, MP_QSTR_finish_us,
               mp_obj_new_int_from_ull(stats.finish_us));
    coffee_usb_dict_store(result, MP_QSTR_sync_us, mp_obj_new_int_from_ull(stats.sync_us));
    coffee_usb_dict_store(result, MP_QSTR_bulk_read_us,
               mp_obj_new_int_from_ull(stats.bulk_read_us));
    coffee_usb_dict_store(result, MP_QSTR_bulk_bytes_read,
               mp_obj_new_int_from_ull(stats.bulk_bytes_read));
    coffee_usb_dict_store(result, MP_QSTR_bulk_read_calls,
               mp_obj_new_int_from_uint(stats.bulk_read_calls));
    coffee_usb_dict_store(result, MP_QSTR_usb_poll_count,
               mp_obj_new_int_from_uint(stats.usb_poll_count));
    coffee_usb_dict_store(result, MP_QSTR_usb_yield_count,
               mp_obj_new_int_from_uint(stats.usb_yield_count));
    coffee_usb_dict_store(result, MP_QSTR_ack_emit_us,
               mp_obj_new_int_from_ull(stats.ack_emit_us));
    coffee_usb_dict_store(result, MP_QSTR_receive_elapsed_us,
               mp_obj_new_int_from_ull(receive_elapsed_us));
    coffee_usb_dict_store(result, MP_QSTR_sha256,
               mp_obj_new_str(record.slots[stats.slot].sha256, 64));
    coffee_usb_dict_store(result, MP_QSTR_release_id,
               mp_obj_new_str(record.slots[stats.slot].release_id, 64));
    return result;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_usb_ota_poc_receive_obj,
                                           5, 5,
                                           coffee_usb_ota_poc_receive);

static mp_obj_t coffee_usb_readinto(size_t n_args, const mp_obj_t *args) {
    mp_buffer_info_t destination;
    mp_get_buffer_raise(args[0], &destination, MP_BUFFER_WRITE);
    if (destination.len > COFFEE_USB_MAX_READ_BYTES) {
        mp_raise_ValueError(MP_ERROR_TEXT("USB read buffer exceeds 64 KiB"));
    }
    mp_int_t timeout_ms = n_args == 2 ? mp_obj_get_int(args[1]) : 10000;
    if (timeout_ms < 1 || timeout_ms > COFFEE_USB_MAX_TIMEOUT_MS) {
        mp_raise_ValueError(MP_ERROR_TEXT("USB read timeout must be 1..10000 ms"));
    }
    if (mp_interrupt_char != -1) {
        mp_raise_msg(&mp_type_OSError,
                     MP_ERROR_TEXT("disable keyboard interrupts before binary USB input"));
    }
#if !MICROPY_HW_USB_CDC && !MICROPY_HW_ESP_USB_SERIAL_JTAG
    mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("USB stdin is unavailable"));
#else
    static const coffee_usb_bulk_read_ops_t ops = {
        .context = NULL,
        .read_available = read_stdin_ring,
        .poll_usb = poll_usb_stdin,
        .yield = yield_usb_reader,
        .now_ms = usb_reader_now_ms,
        .empty_polls_per_yield = 1,
    };
    size_t received = coffee_usb_bulk_read(destination.buf, destination.len,
                                           (uint32_t)timeout_ms, &ops, NULL);
    return mp_obj_new_int_from_uint(received);
#endif
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(coffee_usb_readinto_obj, 1, 2,
                                           coffee_usb_readinto);

static const mp_rom_map_elem_t coffee_usb_globals_table[] = {
    {MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_coffee_usb)},
    {MP_ROM_QSTR(MP_QSTR_readinto), MP_ROM_PTR(&coffee_usb_readinto_obj)},
    {MP_ROM_QSTR(MP_QSTR_ota_poc_receive),
     MP_ROM_PTR(&coffee_usb_ota_poc_receive_obj)},
};
static MP_DEFINE_CONST_DICT(coffee_usb_globals, coffee_usb_globals_table);

const mp_obj_module_t coffee_usb_module = {
    .base = {&mp_type_module},
    .globals = (mp_obj_dict_t *)&coffee_usb_globals,
};

MP_REGISTER_MODULE(MP_QSTR_coffee_usb, coffee_usb_module);
