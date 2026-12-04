#include "coffee_text.h"
#include "brew_elf_check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ELF_MAX_BYTES (256U * 1024U)
#define ELF_MAX_SECTIONS 128U
#define ELF_MAX_PROGRAMS 16U
#define ELF_MAX_SYMBOLS 2048U
#define ELF_MAX_RELOCS 4096U
#define EI_NIDENT 16U
#define ET_DYN 3U
#define PT_LOAD 1U
#define PF_X 1U
#define SHT_NULL 0U
#define SHT_PROGBITS 1U
#define SHT_SYMTAB 2U
#define SHT_STRTAB 3U
#define SHT_RELA 4U
#define SHT_NOBITS 8U
#define SHT_DYNSYM 11U
#define SHF_WRITE 1U
#define SHF_ALLOC 2U
#define SHF_EXECINSTR 4U
#define SHN_UNDEF 0U
#define SHN_ABS 0xfff1U
#define STB_GLOBAL 1U
#define STT_FUNC 2U
#define R_XTENSA_RTLD 2U
#define R_XTENSA_GLOB_DAT 3U
#define R_XTENSA_JMP_SLOT 4U
#define R_XTENSA_RELATIVE 5U

typedef struct {
    uint8_t ident[EI_NIDENT];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint32_t entry;
    uint32_t phoff;
    uint32_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize;
    uint16_t phnum;
    uint16_t shentsize;
    uint16_t shnum;
    uint16_t shstrndx;
} elf32_ehdr_t;

typedef struct {
    uint32_t type;
    uint32_t offset;
    uint32_t vaddr;
    uint32_t paddr;
    uint32_t filesz;
    uint32_t memsz;
    uint32_t flags;
    uint32_t align;
} elf32_phdr_t;

typedef struct {
    uint32_t name;
    uint32_t type;
    uint32_t flags;
    uint32_t addr;
    uint32_t offset;
    uint32_t size;
    uint32_t link;
    uint32_t info;
    uint32_t addralign;
    uint32_t entsize;
} elf32_shdr_t;

typedef struct {
    uint32_t name;
    uint32_t value;
    uint32_t size;
    uint8_t info;
    uint8_t other;
    uint16_t shndx;
} elf32_sym_t;

typedef struct {
    uint32_t offset;
    uint32_t info;
    int32_t addend;
} elf32_rela_t;

enum {
    LOADER_SEC_TEXT = 0,
    LOADER_SEC_BSS,
    LOADER_SEC_DATA,
    LOADER_SEC_RODATA,
    LOADER_SEC_DATA_REL_RO,
    LOADER_SEC_COUNT,
};

typedef struct {
    bool present;
    uint32_t address;
    uint32_t size;
} loader_section_t;

static bool fail(char *reason, size_t capacity, const char *message) {
    if (reason != NULL && capacity != 0) {
        coffee_text_copy(reason, capacity, message);
    }
    return false;
}

static bool range_ok(size_t length, uint32_t offset, uint32_t size) {
    return (size_t)offset <= length && (size_t)size <= length - offset;
}

static bool valid_align(uint32_t value) {
    return value <= 1U || (value & (value - 1U)) == 0;
}

static bool string_ok(const uint8_t *bytes, size_t size, uint32_t offset) {
    return offset < size && memchr(bytes + offset, 0, size - offset) != NULL;
}

static bool loader_mapped(const loader_section_t sections[LOADER_SEC_COUNT],
                          uint32_t address, uint32_t size) {
    uint64_t end = (uint64_t)address + size;
    if (end > UINT32_MAX) return false;
    for (size_t i = 0; i < LOADER_SEC_COUNT; ++i) {
        const loader_section_t *section = &sections[i];
        uint64_t section_end = (uint64_t)section->address + section->size;
        if (section->present && section->size != 0 &&
            address >= section->address && end <= section_end) return true;
    }
    return false;
}

static bool fail_scratch(char *reason, size_t capacity, const char *message,
                         void *scratch) {
    free(scratch);
    return fail(reason, capacity, message);
}

static int loader_section_kind(const uint8_t *name_bytes,
                              const elf32_shdr_t *section) {
    if (section->type == SHT_PROGBITS && (section->flags & SHF_ALLOC) != 0) {
        const char *name = (const char *)name_bytes + section->name;
        if ((section->flags & SHF_EXECINSTR) != 0 && strcmp(name, ".text") == 0)
            return LOADER_SEC_TEXT;
        if ((section->flags & SHF_WRITE) != 0 && strcmp(name, ".data") == 0)
            return LOADER_SEC_DATA;
        if (strcmp(name, ".rodata") == 0) return LOADER_SEC_RODATA;
        if (strcmp(name, ".data.rel.ro") == 0) return LOADER_SEC_DATA_REL_RO;
    } else if (section->type == SHT_NOBITS &&
               (section->flags & (SHF_ALLOC | SHF_WRITE)) ==
                   (SHF_ALLOC | SHF_WRITE) &&
               strcmp((const char *)name_bytes + section->name, ".bss") == 0) {
        return LOADER_SEC_BSS;
    }
    return -1;
}

static bool symbol_index_valid(uint16_t shndx, uint16_t section_count) {
    return shndx == SHN_UNDEF || shndx == SHN_ABS || shndx < section_count;
}

bool coffee_brew_elf_validate(const uint8_t *bytes, size_t length,
                              uint16_t expected_machine,
                              bool require_brew_exports,
                              char *reason, size_t reason_capacity) {
    if (reason != NULL && reason_capacity != 0) reason[0] = '\0';
    if (bytes == NULL || length < sizeof(elf32_ehdr_t) || length > ELF_MAX_BYTES)
        return fail(reason, reason_capacity, "ELF size is outside the accepted range");

    elf32_ehdr_t header;
    memcpy(&header, bytes, sizeof(header));
    if (memcmp(header.ident, "\x7f" "ELF", 4) != 0 ||
        header.ident[4] != 1 || header.ident[5] != 1 || header.ident[6] != 1 ||
        header.type != ET_DYN || header.machine != expected_machine ||
        header.version != 1 || header.ehsize != sizeof(header))
        return fail(reason, reason_capacity, "ELF identity or target is unsupported");
    if (header.phentsize != sizeof(elf32_phdr_t) || header.phnum == 0 ||
        header.phnum > ELF_MAX_PROGRAMS ||
        !range_ok(length, header.phoff,
                  (uint32_t)header.phnum * (uint32_t)sizeof(elf32_phdr_t)))
        return fail(reason, reason_capacity, "ELF program table is truncated or invalid");
    if (header.shentsize != sizeof(elf32_shdr_t) || header.shnum == 0 ||
        header.shnum > ELF_MAX_SECTIONS || header.shstrndx >= header.shnum ||
        !range_ok(length, header.shoff,
                  (uint32_t)header.shnum * (uint32_t)sizeof(elf32_shdr_t)))
        return fail(reason, reason_capacity, "ELF section table is truncated or invalid");

    size_t program_bytes = (size_t)header.phnum * sizeof(elf32_phdr_t);
    size_t section_bytes = (size_t)header.shnum * sizeof(elf32_shdr_t);
    uint8_t *scratch = malloc(program_bytes + section_bytes);
    if (scratch == NULL)
        return fail(reason, reason_capacity,
                    "ELF validator scratch allocation failed");
#define FAIL_SCRATCH(message) \
    fail_scratch(reason, reason_capacity, (message), scratch)
    elf32_phdr_t *programs = (elf32_phdr_t *)scratch;
    elf32_shdr_t *sections =
        (elf32_shdr_t *)(scratch + program_bytes);
    memcpy(programs, bytes + header.phoff,
           header.phnum * sizeof(elf32_phdr_t));
    memcpy(sections, bytes + header.shoff,
           header.shnum * sizeof(elf32_shdr_t));
    const elf32_shdr_t *names = &sections[header.shstrndx];
    if (names->type != SHT_STRTAB || !range_ok(length, names->offset, names->size))
        return FAIL_SCRATCH("ELF section-name table is invalid");
    const uint8_t *name_bytes = bytes + names->offset;
    bool has_executable_load = false;
    for (uint16_t i = 0; i < header.phnum; ++i) {
        const elf32_phdr_t *p = &programs[i];
        if (p->filesz > p->memsz || !range_ok(length, p->offset, p->filesz) ||
            !valid_align(p->align) || (uint64_t)p->vaddr + p->memsz > UINT32_MAX + UINT64_C(1))
            return FAIL_SCRATCH("ELF program segment bounds are invalid");
        if (p->align > 1U && p->offset % p->align != p->vaddr % p->align)
            return FAIL_SCRATCH("ELF program alignment is inconsistent");
        if (p->type == PT_LOAD && (p->flags & PF_X) != 0 && p->memsz != 0)
            has_executable_load = true;
    }
    if (!has_executable_load)
        return FAIL_SCRATCH("ELF has no executable load segment");

    int dynsym_index = -1;
    int dynsym_name_index = -1;
    uint16_t text_section_index = UINT16_MAX;
    loader_section_t loader_sections[LOADER_SEC_COUNT] = { { false, 0, 0 } };
    bool exports[5] = { false, false, false, false, false };
    const char *required[5] = {
        "coffee_brew_algorithm_abi_version",
        "coffee_brew_algorithm_state_size",
        "coffee_brew_algorithm_configure",
        "coffee_brew_algorithm_reset",
        "coffee_brew_algorithm_step"
    };
    for (uint16_t i = 0; i < header.shnum; ++i) {
        const elf32_shdr_t *s = &sections[i];
        if (!string_ok(name_bytes, names->size, s->name))
            return FAIL_SCRATCH("ELF section name is unterminated");
        if (s->type != SHT_NOBITS && !range_ok(length, s->offset, s->size))
            return FAIL_SCRATCH("ELF section extends beyond the file");
        if (!valid_align(s->addralign))
            return FAIL_SCRATCH("ELF section alignment is invalid");
        if (s->type != SHT_NOBITS && s->addralign > 1U &&
            s->offset % s->addralign != 0)
            return FAIL_SCRATCH("ELF section file alignment is invalid");
        if ((s->flags & SHF_ALLOC) != 0 && s->addralign > 1U &&
            s->addr % s->addralign != 0)
            return FAIL_SCRATCH("ELF section address alignment is invalid");

        const char *section_name = (const char *)name_bytes + s->name;
        if (strcmp(section_name, ".dynsym") == 0) {
            if (dynsym_name_index >= 0)
                return FAIL_SCRATCH("ELF loader .dynsym name is duplicated");
            dynsym_name_index = (int)i;
            if (s->type != SHT_DYNSYM)
                return FAIL_SCRATCH("ELF loader .dynsym type is invalid");
        }

        int loader_kind = loader_section_kind(name_bytes, s);
        if (loader_kind >= 0) {
            loader_section_t *mapped = &loader_sections[loader_kind];
            if (mapped->present)
                return FAIL_SCRATCH("ELF loader section is duplicated");
            uint32_t mapped_size = s->size;
            if (loader_kind == LOADER_SEC_TEXT) {
                if (s->size > UINT32_MAX - 3U)
                    return FAIL_SCRATCH("ELF loader text size overflows");
                mapped_size = (s->size + 3U) & ~3U;
                if (!range_ok(length, s->offset, mapped_size))
                    return FAIL_SCRATCH("ELF loader text copy exceeds the file");
                text_section_index = i;
            }
            uint64_t mapped_end = (uint64_t)s->addr + mapped_size;
            if (mapped_end > UINT32_MAX)
                return FAIL_SCRATCH("ELF loader section address overflows");
            for (size_t j = 0; j < LOADER_SEC_COUNT; ++j) {
                const loader_section_t *other = &loader_sections[j];
                uint64_t other_end = (uint64_t)other->address + other->size;
                if (other->present && other->size != 0 && mapped_size != 0 &&
                    s->addr < other_end && other->address < mapped_end)
                    return FAIL_SCRATCH("ELF loader sections overlap");
            }
            mapped->present = true;
            mapped->address = s->addr;
            mapped->size = mapped_size;
        }

        if (s->type == SHT_DYNSYM) {
            if (dynsym_index >= 0 || s->entsize != sizeof(elf32_sym_t) ||
                s->size % sizeof(elf32_sym_t) != 0 ||
                s->size / sizeof(elf32_sym_t) > ELF_MAX_SYMBOLS ||
                s->link >= header.shnum || sections[s->link].type != SHT_STRTAB ||
                !range_ok(length, sections[s->link].offset, sections[s->link].size))
                return FAIL_SCRATCH("ELF dynamic symbol table is invalid");
            dynsym_index = (int)i;
        }
    }
    if (text_section_index == UINT16_MAX ||
        loader_sections[LOADER_SEC_TEXT].size == 0)
        return FAIL_SCRATCH("ELF loader text section is missing");
    if (dynsym_index < 0 || dynsym_name_index != dynsym_index)
        return FAIL_SCRATCH("ELF loader .dynsym table is missing or ambiguous");

    const elf32_shdr_t *dynsym = &sections[dynsym_index];
    const elf32_shdr_t *dynstr = &sections[dynsym->link];
    const char *dynstr_name = (const char *)name_bytes + dynstr->name;
    if (dynstr->type != SHT_STRTAB || strcmp(dynstr_name, ".dynstr") != 0 ||
        dynsym->link == header.shstrndx)
        return FAIL_SCRATCH("ELF loader .dynsym string table is invalid");
    const uint8_t *dynstr_bytes = bytes + dynstr->offset;
    const uint32_t symbol_count = dynsym->size / sizeof(elf32_sym_t);
    const elf32_sym_t *symbols = (const elf32_sym_t *)(bytes + dynsym->offset);
    for (uint32_t i = 0; i < symbol_count; ++i) {
        elf32_sym_t symbol;
        memcpy(&symbol, &symbols[i], sizeof(symbol));
        if (!string_ok(dynstr_bytes, dynstr->size, symbol.name))
            return FAIL_SCRATCH("ELF dynamic symbol name is invalid");
        const uint8_t symbol_type = (uint8_t)(symbol.info & 0x0fU);
        const uint8_t symbol_bind = (uint8_t)(symbol.info >> 4);
        if (symbol_type == STT_FUNC && symbol_bind == STB_GLOBAL) {
            if (!symbol_index_valid(symbol.shndx, header.shnum) ||
                symbol.shndx == SHN_UNDEF || symbol.shndx == SHN_ABS)
                return FAIL_SCRATCH("ELF callable symbol index is invalid");
            const elf32_shdr_t *section = &sections[symbol.shndx];
            if (symbol.shndx != text_section_index ||
                (section->flags & (SHF_ALLOC | SHF_EXECINSTR)) !=
                    (SHF_ALLOC | SHF_EXECINSTR) || symbol.size == 0 ||
                symbol.value < section->addr ||
                (uint64_t)symbol.value + symbol.size >
                    (uint64_t)section->addr + section->size ||
                !loader_mapped(loader_sections, symbol.value, symbol.size))
                return FAIL_SCRATCH("ELF callable export is outside loader text");
            const char *name = (const char *)dynstr_bytes + symbol.name;
            for (size_t j = 0; j < 5; ++j) {
                if (strcmp(name, required[j]) == 0) exports[j] = true;
            }
        } else if (symbol.shndx != SHN_UNDEF && symbol.shndx != SHN_ABS &&
                   symbol.shndx >= header.shnum) {
            /* Linker boundary markers can carry a past-end index. They are
             * ignored by elf_loader unless a relocation names them. */
            if (symbol_type != 0 || symbol_bind != STB_GLOBAL)
                return FAIL_SCRATCH("ELF dynamic symbol section index is invalid");
        }
    }

    uint32_t relocation_count = 0;
    for (uint16_t i = 0; i < header.shnum; ++i) {
        const elf32_shdr_t *relocations = &sections[i];
        if (relocations->type == 9U)
            return FAIL_SCRATCH("ELF REL relocations are unsupported");
        if (relocations->type != SHT_RELA) continue;
        if (relocations->entsize != sizeof(elf32_rela_t) ||
            relocations->size % sizeof(elf32_rela_t) != 0 ||
            relocations->link >= header.shnum || relocations->info >= header.shnum ||
            (sections[relocations->link].type != SHT_DYNSYM &&
             sections[relocations->link].type != SHT_SYMTAB))
            return FAIL_SCRATCH("ELF relocation table indices are invalid");
        const elf32_shdr_t *symtab = &sections[relocations->link];
        if (symtab->entsize != sizeof(elf32_sym_t) ||
            symtab->size % sizeof(elf32_sym_t) != 0 ||
            symtab->link >= header.shnum || sections[symtab->link].type != SHT_STRTAB)
            return FAIL_SCRATCH("ELF relocation symbol table is invalid");
        uint32_t sym_count = symtab->size / sizeof(elf32_sym_t);
        const elf32_sym_t *reloc_symbols =
            (const elf32_sym_t *)(bytes + symtab->offset);
        const elf32_shdr_t *reloc_strtab = &sections[symtab->link];
        const uint8_t *reloc_strings = bytes + reloc_strtab->offset;
        uint32_t count = relocations->size / sizeof(elf32_rela_t);
        if (count > ELF_MAX_RELOCS - relocation_count)
            return FAIL_SCRATCH("ELF relocation count exceeds the accepted limit");
        relocation_count += count;
        const elf32_rela_t *entries =
            (const elf32_rela_t *)(bytes + relocations->offset);
        for (uint32_t j = 0; j < count; ++j) {
            elf32_rela_t entry;
            memcpy(&entry, &entries[j], sizeof(entry));
            uint32_t type = entry.info & 0xffU;
            uint32_t symbol_index = entry.info >> 8;
            if (type != R_XTENSA_RTLD && type != R_XTENSA_GLOB_DAT &&
                type != R_XTENSA_JMP_SLOT && type != R_XTENSA_RELATIVE)
                return FAIL_SCRATCH("ELF relocation type is unsupported");
            if (symbol_index >= sym_count ||
                ((type == R_XTENSA_RTLD || type == R_XTENSA_RELATIVE) &&
                 symbol_index != 0) ||
                ((type == R_XTENSA_GLOB_DAT || type == R_XTENSA_JMP_SLOT) &&
                 symbol_index == 0))
                return FAIL_SCRATCH("ELF relocation symbol index is invalid");
            elf32_sym_t relocated_symbol;
            memcpy(&relocated_symbol,
                   (const uint8_t *)reloc_symbols +
                       symbol_index * sizeof(elf32_sym_t),
                   sizeof(relocated_symbol));
            if (!string_ok(reloc_strings, reloc_strtab->size,
                           relocated_symbol.name) ||
                !symbol_index_valid(relocated_symbol.shndx, header.shnum))
                return FAIL_SCRATCH("ELF relocation symbol metadata is invalid");
            if (type == R_XTENSA_RTLD) {
                /* The pinned Xtensa loader treats RTLD as a no-op: it maps
                 * the address but does not dereference or write it. Dynamic
                 * relocations emitted for .text use sh_info == 0. */
                if (!loader_mapped(loader_sections, entry.offset, 1U))
                    return FAIL_SCRATCH(
                        "ELF RTLD relocation is outside loader sections");
            } else {
                /* The pinned bus-mirror loader maps only its five named
                 * sections; check the entire word the Xtensa relocator writes. */
                if (!loader_mapped(loader_sections, entry.offset,
                                   sizeof(uint32_t)))
                    return FAIL_SCRATCH(
                        "ELF relocation write is outside loader sections");
            }
        }
    }
    if (require_brew_exports) {
        for (size_t i = 0; i < 5; ++i) {
            if (!exports[i])
                return FAIL_SCRATCH("ELF required brew export is missing");
        }
    }
    free(scratch);
    return true;
#undef FAIL_SCRATCH
}
