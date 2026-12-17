/*
 * MicroPython's QSTR scan preprocesses user modules with NO_QSTR, without
 * per-source compile definitions. SQLite has no MicroPython QSTRs; keep its
 * platform-specific amalgamation out of that pass. The normal C compile does
 * not define NO_QSTR and includes the staged amalgamation below.
 */
#ifdef NO_QSTR
/* Intentionally empty during QSTR collection. */
#else
/*
 * Keep the engine configuration at the translation-unit boundary. This
 * wrapper is compiled by multiple usermod targets, some of which do not
 * propagate CMake source properties.
 */
#define SQLITE_OS_OTHER 1
#define SQLITE_THREADSAFE 0
/* The storage task configures its allocator and calls sqlite3_initialize
 * before opening a file. sqlite3_os_init registers the Coffee VFS during
 * that call. Registration and shutdown must not re-enter initialize. */
#define SQLITE_OMIT_AUTOINIT 1
#define SQLITE_ENABLE_MEMSYS5 1
#define SQLITE_WITHOUT_ZONEMALLOC 1
#define SQLITE_OMIT_WAL 1
#define SQLITE_OMIT_LOAD_EXTENSION 1
#define SQLITE_DEFAULT_MEMSTATUS 0
#define SQLITE_TEMP_STORE 3
#define SQLITE_DEFAULT_PAGE_SIZE 4096
#define SQLITE_MAX_LENGTH 8192
#define SQLITE_MAX_SQL_LENGTH 8192

#ifdef ESP_PLATFORM
/*
 * ESP-IDF can evaluate assert expressions in NDEBUG builds. SQLite's release
 * amalgamation has assert expressions that refer to SQLITE_DEBUG-only locals
 * and functions, so restore SQLite's normal release assert behavior only for
 * this translation unit. Keep the project's global assertion policy intact.
 */
#include <sdkconfig.h>
#ifndef SQLITE_DEBUG
#ifndef NDEBUG
#define NDEBUG 1
#endif
#undef CONFIG_COMPILER_ASSERT_NDEBUG_EVALUATE
#define CONFIG_COMPILER_ASSERT_NDEBUG_EVALUATE 0
#endif
#endif
#include "sqlite3.c"
#endif
