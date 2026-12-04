#ifndef COFFEE_BREW_RUNTIME_HOST_PORT_H
#define COFFEE_BREW_RUNTIME_HOST_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <dlfcn.h>

typedef int BaseType_t;
typedef uint32_t TickType_t;
typedef void *TaskHandle_t;
typedef void *SemaphoreHandle_t;
typedef struct { uint32_t unused; } portMUX_TYPE;

#define portMUX_INITIALIZER_UNLOCKED {0}
#define portENTER_CRITICAL(mux) ((void)(mux))
#define portEXIT_CRITICAL(mux) ((void)(mux))
#define pdPASS 1
#define pdTRUE 1
#define portMAX_DELAY UINT32_MAX
#define tskNO_AFFINITY (-1)
#define pdMS_TO_TICKS(value) ((TickType_t)(value))
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define ESP_TASKD_EVENT_PRIO 20
#define ESP_LOGE(tag, format, ...) ((void)(tag), (void)(format))

void *heap_caps_malloc(size_t bytes, int capabilities);
void *heap_caps_calloc(size_t count, size_t bytes, int capabilities);
void heap_caps_free(void *memory);
int64_t esp_timer_get_time(void);
BaseType_t xTaskCreatePinnedToCore(void (*entry)(void *), const char *name,
    uint32_t stack_bytes, void *argument, uint32_t priority,
    TaskHandle_t *task, int core_id);
TickType_t xTaskGetTickCount(void);
void vTaskDelayUntil(TickType_t *wake, TickType_t ticks);
void vTaskDelay(TickType_t ticks);
SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t mutex, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t mutex);
int mbedtls_sha256(const unsigned char *input, size_t length,
                   unsigned char output[32], int is224);

#endif
