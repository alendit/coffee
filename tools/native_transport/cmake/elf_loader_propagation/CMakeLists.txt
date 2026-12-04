cmake_minimum_required(VERSION 3.16)
project(coffee_elf_loader_propagation C)

if(NOT COFFEE_SOURCE_ROOT)
    message(FATAL_ERROR "COFFEE_SOURCE_ROOT is required")
endif()

set(ELF_LOADER_FIXTURE_DIR
    "${CMAKE_BINARY_DIR}/managed_components/espressif__elf_loader")
set(TINYUSB_FIXTURE_DIR
    "${CMAKE_BINARY_DIR}/managed_components/espressif__tinyusb")
set(BT_FIXTURE_DIR "${CMAKE_BINARY_DIR}/esp-idf/bt")
set(IDF_PRIVATE_FIXTURE_DIR "${CMAKE_BINARY_DIR}/esp-idf/esp_hw_support/private")
file(MAKE_DIRECTORY "${ELF_LOADER_FIXTURE_DIR}/include"
                    "${ELF_LOADER_FIXTURE_DIR}/src"
                    "${TINYUSB_FIXTURE_DIR}/src"
                    "${BT_FIXTURE_DIR}"
                    "${IDF_PRIVATE_FIXTURE_DIR}/include")
file(WRITE "${TINYUSB_FIXTURE_DIR}/src/tusb.h"
    "#pragma once\n#define COFFEE_TINYUSB_INCLUDE_PROBE 41\n")
file(WRITE "${ELF_LOADER_FIXTURE_DIR}/include/elf_patch_probe.h" [=[
#pragma once
#include <stdint.h>
typedef struct { uint32_t v_addr; } coffee_elf_section_t;
typedef struct { uint32_t name; uint32_t value; uint8_t info; } elf32_sym_t;
typedef struct { void *addr; const char *name; } coffee_elf_export_t;
typedef struct {
    uint8_t *ptext;
    uint8_t *psegment;
    coffee_elf_section_t sec[1];
    coffee_elf_export_t *symtab;
} esp_elf_t;
void *coffee_elf_loader_export_probe(esp_elf_t *elf, elf32_sym_t *symtab,
                                     const char *strtab);
]=])
set(COFFEE_ELF_LOADER_SOURCE_PREFIX [=[
#include <stdint.h>
#include <string.h>
#include "elf_patch_probe.h"
#define CONFIG_ELF_LOADER_BUS_ADDRESS_MIRROR 1
#define CONFIG_ELF_LOADER_CACHE_OFFSET 1
#define ELF_SEC_TEXT 0
#define STB_GLOBAL 1
#define STT_FUNC 2
#define ELF_ST_BIND(info) ((info) >> 4)
#define ELF_ST_TYPE(info) ((info) & 0x0f)
uintptr_t elf_remap_text(esp_elf_t *elf, uintptr_t symbol_addr) {
    (void)elf;
    return symbol_addr + 0x100;
}
void *coffee_elf_loader_export_probe(esp_elf_t *elf, elf32_sym_t *symtab,
                                     const char *strtab) {
    uint32_t j = 0;
    uint32_t num = 0;
    uint32_t len = 0;
]=])
string(REGEX MATCHALL "\n" COFFEE_ELF_LOADER_PREFIX_LINES
    "${COFFEE_ELF_LOADER_SOURCE_PREFIX}")
list(LENGTH COFFEE_ELF_LOADER_PREFIX_LINES COFFEE_ELF_LOADER_PREFIX_COUNT)
math(EXPR COFFEE_ELF_LOADER_PADDING "679 - ${COFFEE_ELF_LOADER_PREFIX_COUNT}")
if(COFFEE_ELF_LOADER_PADDING LESS 0)
    message(FATAL_ERROR "ELF loader source fixture prefix exceeded line 680")
endif()
string(REPEAT "\n" ${COFFEE_ELF_LOADER_PADDING}
    COFFEE_ELF_LOADER_SOURCE_PADDING)
file(WRITE "${ELF_LOADER_FIXTURE_DIR}/src/esp_elf.c"
    "${COFFEE_ELF_LOADER_SOURCE_PREFIX}${COFFEE_ELF_LOADER_SOURCE_PADDING}")
file(APPEND "${ELF_LOADER_FIXTURE_DIR}/src/esp_elf.c" [=[
                    if ((ELF_ST_BIND(symtab[j].info) == STB_GLOBAL) &&
                            (ELF_ST_TYPE(symtab[j].info) == STT_FUNC)) {
                        len = strlen((const char *)(strtab + symtab[j].name)) + 1;
#if CONFIG_ELF_LOADER_BUS_ADDRESS_MIRROR
                        elf->symtab[num].addr =
                            (void *)(elf->ptext + symtab[j].value - elf->sec[ELF_SEC_TEXT].v_addr);
#else
                        elf->symtab[num].addr =
                            (void *)(elf->psegment + symtab[j].value - elf->svaddr);
#endif
                    }
    (void)len;
    return elf->symtab[num].addr;
}
]=])
file(WRITE "${ELF_LOADER_FIXTURE_DIR}/include/esp_dlfcn.h"
    "#pragma once\nint coffee_elf_loader_link_probe(void);\n")
file(WRITE "${IDF_PRIVATE_FIXTURE_DIR}/include/idf_private_probe.h"
    "#pragma once\nint idf_private_probe(void);\n")
file(WRITE "${IDF_PRIVATE_FIXTURE_DIR}/idf_private_probe.c"
    "#include <idf_private_probe.h>\nint idf_private_probe(void) { return 0; }\n")
file(WRITE "${ELF_LOADER_FIXTURE_DIR}/fake_loader.c"
    "#include <esp_dlfcn.h>\n#include <idf_private_probe.h>\n"
    "int coffee_elf_loader_link_probe(void) { return idf_private_probe(); }\n")

add_library(__idf_esp_hw_support STATIC
    "${IDF_PRIVATE_FIXTURE_DIR}/idf_private_probe.c")
target_include_directories(__idf_esp_hw_support PUBLIC
    "${IDF_PRIVATE_FIXTURE_DIR}/include")
set_property(TARGET __idf_esp_hw_support PROPERTY INTERFACE_SOURCES
    "${IDF_PRIVATE_FIXTURE_DIR}/idf_private_probe.c")

add_library(__idf_espressif__elf_loader STATIC
    "${ELF_LOADER_FIXTURE_DIR}/fake_loader.c"
    "${ELF_LOADER_FIXTURE_DIR}/src/esp_elf.c")
target_include_directories(__idf_espressif__elf_loader PUBLIC
    "${ELF_LOADER_FIXTURE_DIR}/include")
target_link_libraries(__idf_espressif__elf_loader PUBLIC __idf_esp_hw_support)
add_library(idf::espressif__elf_loader ALIAS __idf_espressif__elf_loader)

add_library(__idf_bt INTERFACE)
add_library(idf::bt ALIAS __idf_bt)
add_library(__idf_esp_driver_i2c INTERFACE)
add_library(idf::esp_driver_i2c ALIAS __idf_esp_driver_i2c)
add_library(__idf_espressif__tinyusb INTERFACE)
add_library(idf::espressif__tinyusb ALIAS __idf_espressif__tinyusb)

function(idf_component_get_property output component property)
    if(component STREQUAL "bt")
        if(property STREQUAL "COMPONENT_DIR")
            set(value "${BT_FIXTURE_DIR}")
        elseif(property STREQUAL "COMPONENT_LIB")
            set(value "__idf_bt")
        else()
            message(FATAL_ERROR "unexpected bt component property: ${property}")
        endif()
    elseif(component STREQUAL "esp_driver_i2c" AND property STREQUAL "COMPONENT_LIB")
        set(value "__idf_esp_driver_i2c")
    elseif(component STREQUAL "espressif__tinyusb")
        if(property STREQUAL "COMPONENT_DIR")
            set(value "${TINYUSB_FIXTURE_DIR}")
        else()
            message(FATAL_ERROR
                "unexpected TinyUSB component property: ${property}")
        endif()
    elseif(component STREQUAL "espressif__elf_loader")
        if(property STREQUAL "COMPONENT_DIR")
            set(value "${ELF_LOADER_FIXTURE_DIR}")
        elseif(property STREQUAL "COMPONENT_LIB")
            set(value "__idf_espressif__elf_loader")
        else()
            message(FATAL_ERROR "unexpected elf_loader component property: ${property}")
        endif()
    else()
        message(FATAL_ERROR "unexpected managed component namespace: ${component}")
    endif()
    set(${output} "${value}" PARENT_SCOPE)
endfunction()

# Mirror the pinned MicroPython source collector. It must not follow a link-only
# IDF dependency into private SDK sources/includes while still retaining its link.
function(usermod_gather_sources sources_var includes_var included_var lib)
    if(NOT ${lib} IN_LIST ${included_var})
        list(APPEND ${included_var} ${lib})
        if(NOT TARGET ${lib})
            return()
        endif()
        get_target_property(lib_sources ${lib} INTERFACE_SOURCES)
        if(lib_sources)
            list(APPEND ${sources_var} ${lib_sources})
        endif()
        get_target_property(lib_includes ${lib} INTERFACE_INCLUDE_DIRECTORIES)
        if(lib_includes)
            list(APPEND ${includes_var} ${lib_includes})
        endif()
        get_target_property(trans_deps ${lib} INTERFACE_LINK_LIBRARIES)
        if(trans_deps)
            foreach(sub_lib ${trans_deps})
                usermod_gather_sources(${sources_var} ${includes_var}
                    ${included_var} ${sub_lib})
            endforeach()
        endif()
        set(${sources_var} ${${sources_var}} PARENT_SCOPE)
        set(${includes_var} ${${includes_var}} PARENT_SCOPE)
        set(${included_var} ${${included_var}} PARENT_SCOPE)
    endif()
endfunction()

add_library(usermod INTERFACE)
add_library(micropython_flattened INTERFACE)
target_link_libraries(micropython_flattened INTERFACE usermod)
add_library(m5unified_usermod INTERFACE)
target_link_libraries(m5unified_usermod INTERFACE usermod)

set(MICROPY_DIR "${CMAKE_BINARY_DIR}/micropython")
file(MAKE_DIRECTORY "${MICROPY_DIR}/extmod")
file(WRITE "${MICROPY_DIR}/extmod/moddeflate.c" "int main(void) { return 0; }\n")
include("${COFFEE_SOURCE_ROOT}/firmware/native_transport/micropython.cmake")

get_target_property(ELF_LOADER_TARGET_SOURCES
    __idf_espressif__elf_loader SOURCES)
if(NOT "${ELF_LOADER_TARGET_SOURCES}" MATCHES
        "${CMAKE_BINARY_DIR}/coffee_elf_loader_patch/src/esp_elf.c" OR
   "${ELF_LOADER_TARGET_SOURCES}" MATCHES
        "${ELF_LOADER_FIXTURE_DIR}/src/esp_elf.c")
    message(FATAL_ERROR "elf_loader target did not switch to patched build-local esp_elf.c")
endif()

set(gathered_sources)
set(gathered_includes)
set(gathered_modules)
usermod_gather_sources(gathered_sources gathered_includes gathered_modules usermod)
if(NOT "${gathered_includes}" MATCHES
        "${ELF_LOADER_FIXTURE_DIR}/include")
    message(FATAL_ERROR "MicroPython gather missed esp_dlfcn.h include root")
endif()
if("${gathered_includes}" MATCHES "${IDF_PRIVATE_FIXTURE_DIR}/include" OR
   "${gathered_sources}" MATCHES "idf_private_probe.c")
    message(FATAL_ERROR "MicroPython gather recursed into private IDF component sources")
endif()

# The production interface supplies all firmware sources and Xtensa flags; this
# graph witness isolates only its include/link propagation for host consumers.
set_property(TARGET usermod_coffee_uart PROPERTY INTERFACE_SOURCES "")
set_property(TARGET usermod_coffee_uart PROPERTY INTERFACE_COMPILE_OPTIONS "")
set_property(TARGET usermod_coffee_ble PROPERTY INTERFACE_SOURCES "")
set_property(TARGET usermod PROPERTY INTERFACE_COMPILE_OPTIONS "")

file(WRITE "${CMAKE_BINARY_DIR}/micropython_probe.c"
    "#include <esp_dlfcn.h>\n#include <tusb.h>\n"
    "int main(void) { return coffee_elf_loader_link_probe() + "
    "COFFEE_TINYUSB_INCLUDE_PROBE - 41; }\n")
file(WRITE "${CMAKE_BINARY_DIR}/m5unified_probe.c"
    "#include <esp_dlfcn.h>\n#include <tusb.h>\n"
    "int main(void) { return coffee_elf_loader_link_probe() + "
    "COFFEE_TINYUSB_INCLUDE_PROBE - 41; }\n")

add_executable(micropython_probe "${CMAKE_BINARY_DIR}/micropython_probe.c")
target_link_libraries(micropython_probe PRIVATE micropython_flattened)
add_executable(m5unified_probe "${CMAKE_BINARY_DIR}/m5unified_probe.c")
target_link_libraries(m5unified_probe PRIVATE m5unified_usermod)

file(WRITE "${CMAKE_BINARY_DIR}/elf_loader_dynsym_probe.c" [=[
#include <stdint.h>
#include "elf_patch_probe.h"
int main(void) {
    uint8_t text[512] = {0};
    coffee_elf_export_t exports[1] = {{0}};
    elf32_sym_t symbols[1] = {{0, 0x20, 0x12}};
    esp_elf_t elf = {0};
    elf.ptext = text;
    elf.symtab = exports;
    return coffee_elf_loader_export_probe(&elf, symbols, "") ==
        (void *)(text + 0x120) ? 0 : 1;
}
]=])
add_executable(elf_loader_dynsym_probe
    "${CMAKE_BINARY_DIR}/elf_loader_dynsym_probe.c")
target_link_libraries(elf_loader_dynsym_probe PRIVATE
    __idf_espressif__elf_loader)
