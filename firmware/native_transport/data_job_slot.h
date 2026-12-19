#ifndef COFFEE_DATA_JOB_SLOT_H
#define COFFEE_DATA_JOB_SLOT_H

#include "data_plane.h"

// Hold the data-plane lock over directory operations.
// Ownership transfers on successful completion only. Release any retired
// block after leaving the critical section.
extern "C" {
uint32_t coffee_job_begin(uint8_t kind, uint8_t state, uint8_t **retired);
void coffee_job_status(uint32_t id, uint8_t state, const char *error);
void coffee_job_file(uint32_t id, const char *name);
bool coffee_job_complete(uint32_t id, const coffee_job_delivery_t *delivery,
                         uint8_t *payload, uint8_t **retired);
bool coffee_job_read(uint32_t id, coffee_data_job_t *result);
bool coffee_job_page(uint32_t id, uint32_t offset, uint8_t *bytes, uint16_t capacity,
                     uint16_t *length, uint16_t *total);
#ifndef ESP_PLATFORM
void coffee_job_counter(uint32_t next);
// The host supplies a completed JSON page. Delivery takes its own lock.
void coffee_job_json(uint32_t id, const char *json,
                     const coffee_job_delivery_t *reply, uint32_t capacity);
#endif
}

#endif
