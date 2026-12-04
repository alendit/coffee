#ifndef COFFEE_BREW_ELF_CHECK_H
#define COFFEE_BREW_ELF_CHECK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bool coffee_brew_elf_validate(const uint8_t *bytes, size_t length,
                              uint16_t expected_machine,
                              bool require_brew_exports,
                              char *reason, size_t reason_capacity);

#ifdef __cplusplus
}
#endif

#endif
