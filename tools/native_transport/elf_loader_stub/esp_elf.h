#ifndef TEST_ESP_ELF_H
#define TEST_ESP_ELF_H
#include <stddef.h>
#include <stdint.h>
typedef struct { void *addr; char *name; } esp_symtab_t;
typedef struct { uint16_t num; esp_symtab_t *symtab; } esp_elf_t;
int esp_elf_init(esp_elf_t *elf);
int esp_elf_relocate(esp_elf_t *elf, const uint8_t *bytes);
void esp_elf_deinit(esp_elf_t *elf);
#endif
