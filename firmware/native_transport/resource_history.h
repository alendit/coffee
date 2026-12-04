#ifndef COFFEE_RESOURCE_HISTORY_H
#define COFFEE_RESOURCE_HISTORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_RESOURCE_LOG_LINE_MAX_BYTES 2048U
#define COFFEE_RESOURCE_LOG_FILE_MAX_BYTES (4U * 1024U * 1024U)
#define COFFEE_RESOURCE_LOG_TOTAL_MAX_BYTES (8U * 1024U * 1024U)
#define COFFEE_RESOURCE_LOG_CURRENT_NAME "resource-history.jsonl"
#define COFFEE_RESOURCE_LOG_PREVIOUS_NAME "resource-history-previous.jsonl"

typedef struct {
    bool okay;
    bool recovered_tail;
    bool rotated;
    char error[48];
} coffee_resource_history_result_t;

#ifdef __cplusplus
extern "C" {
#endif

bool coffee_resource_history_name_valid(const char *name);
coffee_resource_history_result_t coffee_resource_history_append(
    const char *directory, const uint8_t *line, size_t length);

#ifdef __cplusplus
}
#endif

#endif
