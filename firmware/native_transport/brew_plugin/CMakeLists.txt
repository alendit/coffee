cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(coffee_brew_algorithm)

# project_so links with -nostdlib, so -static-libgcc alone leaves compiler
# runtime helpers unresolved for the dynamic loader. Add the selected target
# libgcc archive explicitly; the linker extracts only referenced helper code.
execute_process(COMMAND "${CMAKE_C_COMPILER}" -print-libgcc-file-name
    OUTPUT_VARIABLE COFFEE_BREW_LIBGCC
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE COFFEE_BREW_LIBGCC_RESULT)
if(NOT COFFEE_BREW_LIBGCC_RESULT EQUAL 0 OR
   NOT EXISTS "${COFFEE_BREW_LIBGCC}")
    message(FATAL_ERROR "Could not locate the target libgcc archive")
endif()
set(ELF_LIBS "${COFFEE_BREW_LIBGCC}")

include(elf_loader)
project_so(coffee_brew_algorithm)
