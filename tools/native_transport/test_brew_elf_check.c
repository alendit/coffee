#include "brew_elf_check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t read_u32(const uint8_t *bytes, size_t offset) {
    uint32_t value;
    memcpy(&value, bytes + offset, sizeof(value));
    return value;
}

static uint16_t read_u16(const uint8_t *bytes, size_t offset) {
    uint16_t value;
    memcpy(&value, bytes + offset, sizeof(value));
    return value;
}

static void write_u32(uint8_t *bytes, size_t offset, uint32_t value) {
    memcpy(bytes + offset, &value, sizeof(value));
}

static bool find_section(const uint8_t *bytes, size_t length,
                         const char *wanted, size_t *header_offset,
                         uint32_t *address, uint32_t *section_size) {
    uint32_t table_offset = read_u32(bytes, 32);
    uint16_t entry_size = read_u16(bytes, 46);
    uint16_t count = read_u16(bytes, 48);
    uint16_t names_index = read_u16(bytes, 50);
    if (entry_size < 40 || names_index >= count ||
        (size_t)table_offset + (size_t)count * entry_size > length)
        return false;
    size_t names_header = (size_t)table_offset +
        (size_t)names_index * entry_size;
    uint32_t names_offset = read_u32(bytes, names_header + 16U);
    uint32_t names_size = read_u32(bytes, names_header + 20U);
    if ((size_t)names_offset > length ||
        (size_t)names_size > length - names_offset)
        return false;
    const char *names = (const char *)bytes + names_offset;
    for (uint16_t i = 0; i < count; ++i) {
        size_t offset = (size_t)table_offset + (size_t)i * entry_size;
        uint32_t name = read_u32(bytes, offset);
        if (name >= names_size ||
            memchr(names + name, 0, names_size - name) == NULL)
            continue;
        if (strcmp(names + name, wanted) == 0) {
            if (header_offset != NULL) *header_offset = offset;
            if (address != NULL) *address = read_u32(bytes, offset + 12U);
            if (section_size != NULL) *section_size = read_u32(bytes, offset + 20U);
            return true;
        }
    }
    return false;
}

static bool rejects(const uint8_t *bytes, size_t size) {
    char reason[96];
    return !coffee_brew_elf_validate(bytes, size, 94, true,
                                     reason, sizeof(reason));
}

int main(int argc, char **argv) {
    if (argc != 2 && argc != 3) return 2;
    bool require_exports = argc == 3 &&
        strcmp(argv[2], "--require-brew-exports") == 0;
    FILE *file = fopen(argv[1], "rb");
    if (file == NULL || fseek(file, 0, SEEK_END) != 0) return 3;
    long size = ftell(file);
    if (size <= 0 || fseek(file, 0, SEEK_SET) != 0) return 4;
    uint8_t *bytes = malloc((size_t)size);
    if (bytes == NULL || fread(bytes, 1, (size_t)size, file) != (size_t)size) return 5;
    fclose(file);
    char reason[96];
    if (!coffee_brew_elf_validate(bytes, (size_t)size, 94, require_exports,
                                  reason, sizeof(reason))) {
        fprintf(stderr, "valid target ELF rejected: %s\n", reason);
        return 6;
    }
    if (coffee_brew_elf_validate(bytes, (size_t)size - 1, 94, false,
                                 reason, sizeof(reason))) {
        fprintf(stderr, "truncated target probe accepted\n");
        return 7;
    }
    uint8_t saved[4];
    memcpy(saved, bytes + 32, sizeof(saved));
    memset(bytes + 32, 0xff, sizeof(saved));
    if (coffee_brew_elf_validate(bytes, (size_t)size, 94, false,
                                 reason, sizeof(reason))) {
        fprintf(stderr, "bad section offset accepted\n");
        return 8;
    }
    memcpy(bytes + 32, saved, sizeof(saved));
    if (coffee_brew_elf_validate(bytes, (size_t)size, 3, false,
                                 reason, sizeof(reason))) {
        fprintf(stderr, "wrong machine accepted\n");
        return 9;
    }
    memcpy(bytes + 32, saved, sizeof(saved));
    uint32_t section_offset = read_u32(bytes, 32);
    uint16_t section_size;
    uint16_t section_count;
    memcpy(&section_size, bytes + 46, sizeof(section_size));
    memcpy(&section_count, bytes + 48, sizeof(section_count));
    size_t relocation_offset = 0;
    for (uint16_t i = 0; i < section_count; ++i) {
        size_t section = (size_t)section_offset +
            (size_t)i * section_size;
        if (read_u32(bytes, section + 4U) == 4U) {
            relocation_offset = read_u32(bytes, section + 16U);
            break;
        }
    }
    if (relocation_offset == 0 ||
        relocation_offset + 12U > (size_t)size) {
        fprintf(stderr, "target fixture has no bounded RELA table\n");
        return 10;
    }
    uint32_t saved_relocation_offset = read_u32(bytes, relocation_offset);
    uint32_t saved_relocation_info = read_u32(bytes, relocation_offset + 4U);

    uint32_t got_address = 0;
    uint32_t got_size = 0;
    if (!find_section(bytes, (size_t)size, ".got", NULL,
                      &got_address, &got_size) || got_size == 0) {
        fprintf(stderr, "target fixture has no nonempty .got section\n");
        return 13;
    }
    write_u32(bytes, relocation_offset, got_address);
    if (!rejects(bytes, (size_t)size)) {
        fprintf(stderr, "relocation into unmapped .got was accepted\n");
        return 14;
    }
    write_u32(bytes, relocation_offset, saved_relocation_offset);

    uint32_t text_address = 0;
    uint32_t text_size = 0;
    if (!find_section(bytes, (size_t)size, ".text", NULL,
                      &text_address, &text_size) || text_size < 4U) {
        fprintf(stderr, "target fixture has no usable .text section\n");
        return 15;
    }

    size_t named_dynsym_header = 0;
    size_t hash_header = 0;
    if (!find_section(bytes, (size_t)size, ".dynsym", &named_dynsym_header,
                      NULL, NULL) ||
        !find_section(bytes, (size_t)size, ".hash", &hash_header,
                      NULL, NULL)) {
        fprintf(stderr, "target fixture lacks duplicate-name test sections\n");
        return 21;
    }
    uint32_t saved_hash_name = read_u32(bytes, hash_header);
    write_u32(bytes, hash_header, read_u32(bytes, named_dynsym_header));
    if (!rejects(bytes, (size_t)size)) {
        fprintf(stderr, "non-symbol-table duplicate .dynsym name was accepted\n");
        return 22;
    }
    write_u32(bytes, hash_header, saved_hash_name);

    uint32_t mapped_text_size = (text_size + 3U) & ~3U;
    write_u32(bytes, relocation_offset,
              text_address + mapped_text_size - 2U);
    write_u32(bytes, relocation_offset + 4U, 0x00000104U);
    if (!rejects(bytes, (size_t)size)) {
        fprintf(stderr,
                "relocation word crossing loader-mapped .text was accepted\n");
        return 16;
    }
    write_u32(bytes, relocation_offset, saved_relocation_offset);
    write_u32(bytes, relocation_offset + 4U, saved_relocation_info);

    size_t dynsym_header = 0;
    uint32_t dynsym_size = 0;
    if (!find_section(bytes, (size_t)size, ".dynsym", &dynsym_header,
                      NULL, &dynsym_size)) {
        fprintf(stderr, "target fixture has no dynamic symbol table\n");
        return 17;
    }
    uint32_t dynsym_offset = read_u32(bytes, dynsym_header + 16U);
    uint32_t dynstr_index = read_u32(bytes, dynsym_header + 24U);
    uint32_t section_table = read_u32(bytes, 32);
    uint16_t section_entry_size = section_size;
    if (dynstr_index >= section_count ||
        (size_t)section_table + (size_t)section_count * section_entry_size >
            (size_t)size) {
        fprintf(stderr, "dynamic symbol string table index is invalid\n");
        return 18;
    }
    size_t dynstr_header = (size_t)section_table +
        (size_t)dynstr_index * section_entry_size;
    uint32_t dynstr_offset = read_u32(bytes, dynstr_header + 16U);
    uint32_t dynstr_size = read_u32(bytes, dynstr_header + 20U);
    size_t step_symbol = 0;
    for (uint32_t offset = 0; offset + 16U <= dynsym_size; offset += 16U) {
        size_t symbol = (size_t)dynsym_offset + offset;
        uint32_t name = read_u32(bytes, symbol);
        if ((size_t)dynstr_offset > (size_t)size ||
            (size_t)dynstr_size > (size_t)size - dynstr_offset ||
            name >= dynstr_size ||
            memchr(bytes + dynstr_offset + name, 0, dynstr_size - name) == NULL)
            continue;
        if (strcmp((const char *)bytes + dynstr_offset + name,
                   "coffee_brew_algorithm_step") == 0) {
            step_symbol = symbol;
            break;
        }
    }
    if (step_symbol == 0) {
        fprintf(stderr, "target fixture has no brew step export\n");
        return 19;
    }
    uint32_t saved_step_value = read_u32(bytes, step_symbol + 4U);
    write_u32(bytes, step_symbol + 4U, text_address + text_size - 1U);
    if (!rejects(bytes, (size_t)size)) {
        fprintf(stderr, "brew step export beyond .text was accepted\n");
        return 20;
    }
    write_u32(bytes, step_symbol + 4U, saved_step_value);

    write_u32(bytes, relocation_offset, UINT32_MAX);
    if (coffee_brew_elf_validate(bytes, (size_t)size, 94, require_exports,
                                 reason, sizeof(reason))) {
        fprintf(stderr, "out-of-range relocation offset accepted\n");
        return 11;
    }
    write_u32(bytes, relocation_offset, saved_relocation_offset);
    write_u32(bytes, relocation_offset + 4U, 0x00000102U);
    if (coffee_brew_elf_validate(bytes, (size_t)size, 94, require_exports,
                                 reason, sizeof(reason))) {
        fprintf(stderr, "RTLD relocation with nonzero symbol index accepted\n");
        return 12;
    }
    write_u32(bytes, relocation_offset + 4U, saved_relocation_info);
    printf("PASS Xtensa ELF; rejects truncation, unmapped relocation, "
           "partial write, out-of-text export, duplicate .dynsym name, "
           "wrong machine, and bad RELA bounds/index\n");
    free(bytes);
    return 0;
}
