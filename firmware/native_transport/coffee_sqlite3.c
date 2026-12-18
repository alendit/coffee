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

#if defined(ESP_PLATFORM) && defined(__XTENSA__)
/* The linked row-reader checks use private offsets in this pinned
 * engine. A new SQLite, flag assignment or target layout needs review. */
#include <stddef.h>
_Static_assert(SQLITE_VERSION_NUMBER == 3054001 && SQLITE_THREADSAFE == 0,
               "review scalar SQLite stack paths for this engine");
_Static_assert(offsetof(sqlite3, pErr) == 0x124 && offsetof(sqlite3, pParse) == 0x114,
               "SQLite error and parser slots");
_Static_assert(offsetof(Vdbe, aVar) == 100 && sizeof(Mem) == 40 && SQLITE_MISUSE == 21,
               "SQLite parameter and error paths");
_Static_assert(offsetof(Mem, flags) == 16 && (MEM_Dyn | MEM_Agg) == 0x9000,
               "SQLite value destructor flags");
_Static_assert(MEM_Null == 1 && (MEM_Str | MEM_Blob) == 18 && MEM_Dyn == 0x1000,
               "SQLite error cell and buffer flags");
_Static_assert(SQLITE_RANGE == 25 && SQLITE_NOMEM == 7 && SQLITE_IOERR == 10 &&
               SQLITE_TOOBIG == 18,
               "SQLite scalar error dispatch");
#endif
#endif
