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

#include "coffee_usb_wire.h"

#define COFFEE_USB_MAX_READ_BYTES (64U * 1024U)
#define COFFEE_USB_MAX_TIMEOUT_MS 10000

static void coffee_usb_dict_store(mp_obj_t dict, qstr key, mp_obj_t value) {
    mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(key), value);
}

uint32_t coffee_usb_ring(uint8_t *destination, uint32_t capacity) {
    size_t available = ringbuf_avail(&stdin_ringbuf);
    size_t count = available < capacity ? available : capacity;
    if (count != 0 && ringbuf_get_bytes(&stdin_ringbuf, destination, count) != 0) {
        return 0;
    }
    return count;
}

void coffee_usb_poll(void) {
#if MICROPY_HW_ESP_USB_SERIAL_JTAG
    usb_serial_jtag_poll_rx();
#endif
#if MICROPY_HW_USB_CDC
    mp_usbd_cdc_poll_interfaces(0);
#endif
}

void coffee_usb_yield(void) {
    MICROPY_EVENT_POLL_HOOK
}

void coffee_usb_pause(void) {
    vTaskDelay(1);
}

uint64_t coffee_usb_clock_ms(void) {
    return (uint64_t)esp_timer_get_time() / 1000U;
}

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

bool coffee_usb_cdc_connected(void) {
#if MICROPY_HW_USB_CDC
    return tud_cdc_connected();
#else
    return false;
#endif
}

uint32_t coffee_usb_cdc_write(const uint8_t *bytes, uint32_t length) {
#if MICROPY_HW_USB_CDC
    uint32_t room = tud_cdc_write_available();
    return room ? tud_cdc_write(bytes, length < room ? length : room) : 0;
#else
    (void)bytes;
    (void)length;
    return 0;
#endif
}

void coffee_usb_cdc_flush(void) {
#if MICROPY_HW_USB_CDC
    tud_cdc_write_flush();
#endif
}

void coffee_usb_cdc_poll(void) {
#if MICROPY_HW_USB_CDC
    mp_usbd_task();
#endif
}

bool coffee_usb_serial_connected(void) {
#if MICROPY_HW_ESP_USB_SERIAL_JTAG
    return usb_serial_jtag_is_connected();
#else
    return false;
#endif
}

uint32_t coffee_usb_serial_write(const uint8_t *bytes, uint32_t length, uint32_t ms) {
#if MICROPY_HW_ESP_USB_SERIAL_JTAG
    int written = usb_serial_jtag_write_bytes(bytes, length, pdMS_TO_TICKS(ms));
    return written > 0 ? (uint32_t)written : 0;
#else
    (void)bytes;
    (void)length;
    (void)ms;
    return 0;
#endif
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

    uint64_t receive_elapsed_us = 0;
    coffee_usb_ota_poc_receive_stats_t stats = {0};
    coffee_usb_ota_poc_record_t record = {0};
    switch (coffee_usb_transfer((uint32_t)size, sha256, release_id,
                                args[4] == mp_const_true, &stats, &record,
                                &receive_elapsed_us)) {
        case COFFEE_WIRE_OK: break;
        case COFFEE_WIRE_READY_FAILED:
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("USB OTA POC READY event could not be sent"));
        case COFFEE_WIRE_TIMEOUT:
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("USB OTA POC payload timed out"));
        case COFFEE_WIRE_WRITE_FAILED:
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("USB OTA POC storage write failed"));
        case COFFEE_WIRE_ACK_FAILED:
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("USB OTA POC ACK could not be sent"));
        case COFFEE_WIRE_FINISH_FAILED:
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("USB OTA POC final hash or sync failed"));
        default:
            mp_raise_msg(&mp_type_OSError,
                         MP_ERROR_TEXT("USB OTA POC receive could not start"));
    }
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
    size_t received = coffee_usb_bulk_read(destination.buf, destination.len,
                                           (uint32_t)timeout_ms, false, NULL);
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
