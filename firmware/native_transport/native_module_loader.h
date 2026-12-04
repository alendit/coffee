#ifndef COFFEE_NATIVE_MODULE_LOADER_H
#define COFFEE_NATIVE_MODULE_LOADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_NATIVE_MODULE_SD_ROOT "/sd/modules"

#ifdef __cplusplus
extern "C" {
#endif

/* Zero-initialize before first use. A bounded, immutable input snapshot.
 * Image bytes are borrowed when aligned;
 * SD input and unaligned image input use temporary PSRAM until relocation. */
typedef struct {
    const uint8_t *bytes;
    size_t length;
    void *owned;
    bool from_sd;
} coffee_native_module_input_t;

/* Select exactly one source: non-NULL sd_path reads that file, otherwise read
 * image_path. An absent or invalid requested SD module never falls back. */
bool coffee_native_module_read(coffee_native_module_input_t *input,
    const char *image_path, const char *sd_path, char *reason, size_t capacity);
void coffee_native_module_release(coffee_native_module_input_t *input);
/* The caller must validate the input ELF before entering the vendor relocator.
 * Open consumes the input on both success and failure. */
void *coffee_native_module_open(coffee_native_module_input_t *input);
void *coffee_native_module_symbol(void *handle, const char *name);
int coffee_native_module_close(void *handle);

#ifdef __cplusplus
}
#endif

#endif
