/* Only the SDK relocation/allocation boundary is replaced. The production
 * image lookup, source selection, IO, validation and module owner stay real. */
#include "esp_elf.h"
#include "esp_heap_caps.h"
#include <stdlib.h>
#include <string.h>

int test_heap_live;
int test_heap_fail;
int test_init_fail;
int test_relocate_fail;
int test_relocations;
int test_deinitializations;
size_t test_input_length;
uint8_t test_input[256 * 1024];

__attribute__((weak)) void *heap_caps_malloc(size_t length, int caps) {
    (void)caps;
    if (test_heap_fail) return NULL;
    void *result = malloc(length);
    if (result) ++test_heap_live;
    return result;
}
__attribute__((weak)) void *heap_caps_calloc(size_t n, size_t size, int caps) {
    void *result = heap_caps_malloc(n * size, caps);
    if (result) memset(result, 0, n * size);
    return result;
}
__attribute__((weak)) void heap_caps_free(void *memory) {
    if (memory) { --test_heap_live; free(memory); }
}
int esp_elf_init(esp_elf_t *elf) {
    memset(elf, 0, sizeof(*elf));
    return test_init_fail ? -1 : 0;
}
int esp_elf_relocate(esp_elf_t *elf, const uint8_t *bytes) {
    static esp_symtab_t symbol = { (void *)(uintptr_t)0x1234, "entry" };
    ++test_relocations;
    if (test_relocate_fail) return -1;
    if (test_input_length > sizeof(test_input)) abort();
    memcpy(test_input, bytes, test_input_length);
    elf->symtab = &symbol;
    elf->num = 1;
    return 0;
}
void esp_elf_deinit(esp_elf_t *elf) {
    ++test_deinitializations;
    memset(elf, 0, sizeof(*elf));
}
