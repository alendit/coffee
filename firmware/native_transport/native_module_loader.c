#include "coffee_text.h"
#include "native_module_loader.h"
#include "coffee_release_assets.h"

#include "esp_elf.h"
#include "esp_heap_caps.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define MODULE_MAX_BYTES (256U * 1024U)

static bool failure(coffee_native_module_input_t *input, char *reason,
                    size_t capacity, const char *message) {
    coffee_native_module_release(input);
    if (reason != NULL && capacity != 0) coffee_text_copy(reason, capacity, message);
    return false;
}

void coffee_native_module_release(coffee_native_module_input_t *input) {
    if (input == NULL) return;
    if (input->owned != NULL) heap_caps_free(input->owned);
    memset(input, 0, sizeof(*input));
}

bool coffee_native_module_read(coffee_native_module_input_t *input,
    const char *image_path, const char *sd_path, char *reason, size_t capacity) {
    if (input == NULL) return false;
    coffee_native_module_release(input);
    if (reason != NULL && capacity != 0) reason[0] = '\0';
    FILE *file = sd_path == NULL ? NULL : fopen(sd_path, "rb");
    if (file == NULL && sd_path != NULL)
        return failure(input, reason, capacity,
            errno == ENOENT || errno == ENODEV ? "module_missing" : "module_read_failed");
    if (file != NULL) {
        if (fseek(file, 0, SEEK_END) != 0) {
            fclose(file);
            return failure(input, reason, capacity, "module_seek_failed");
        }
        long length = ftell(file);
        if (length <= 0 || length > MODULE_MAX_BYTES ||
                fseek(file, 0, SEEK_SET) != 0) {
            fclose(file);
            return failure(input, reason, capacity, "module_size_invalid");
        }
        input->owned = heap_caps_malloc((size_t)length,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        bool ok = input->owned != NULL &&
            fread(input->owned, 1, (size_t)length, file) == (size_t)length;
        if (fclose(file) != 0) ok = false;
        if (!ok) return failure(input, reason, capacity,
            input->owned == NULL ? "module_buffer_allocation_failed" : "module_read_failed");
        input->bytes = input->owned;
        input->length = (size_t)length;
        input->from_sd = true;
        return true;
    }
    if (!coffee_release_asset_find(image_path, &input->bytes, &input->length))
        return failure(input, reason, capacity, "module_missing");
    if (input->length == 0 || input->length > MODULE_MAX_BYTES)
        return failure(input, reason, capacity, "module_size_invalid");
    /* The release payload's file records need not be word aligned. The ELF
     * implementation casts headers, so give it aligned input on every target. */
    if ((uintptr_t)input->bytes % 4U != 0) {
        input->owned = heap_caps_malloc(input->length,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (input->owned == NULL)
            return failure(input, reason, capacity, "module_buffer_allocation_failed");
        memcpy(input->owned, input->bytes, input->length);
        input->bytes = input->owned;
    }
    return true;
}

void *coffee_native_module_open(coffee_native_module_input_t *input) {
    if (input == NULL || input->bytes == NULL) return NULL;
    esp_elf_t *elf = heap_caps_calloc(1, sizeof(*elf), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool initialized = elf != NULL && esp_elf_init(elf) == 0;
    bool loaded = initialized && esp_elf_relocate(elf, input->bytes) == 0;
    coffee_native_module_release(input);
    if (loaded) return elf;
    if (initialized) esp_elf_deinit(elf);
    if (elf != NULL) heap_caps_free(elf);
    return NULL;
}

void *coffee_native_module_symbol(void *handle, const char *name) {
    esp_elf_t *elf = handle;
    if (elf == NULL || name == NULL || elf->symtab == NULL) return NULL;
    for (size_t i = 0; i < elf->num; ++i) {
        if (elf->symtab[i].name != NULL && strcmp(elf->symtab[i].name, name) == 0)
            return elf->symtab[i].addr;
    }
    return NULL;
}

int coffee_native_module_close(void *handle) {
    if (handle == NULL) return -1;
    esp_elf_deinit(handle);
    heap_caps_free(handle);
    return 0;
}
