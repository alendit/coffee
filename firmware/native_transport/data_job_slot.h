#ifndef COFFEE_DATA_JOB_SLOT_H
#define COFFEE_DATA_JOB_SLOT_H

#include "data_plane.h"

// Private in-memory owner for a public job receipt. The large payload is
// allocated separately so the fixed receipt ring stays in internal RAM.
struct coffee_data_job_slot_t {
    uint32_t id;
    uint8_t kind;
    uint8_t state;
    uint8_t eof;
    uint16_t length;
    uint32_t next_offset;
    uint32_t storage_queue_us;
    uint32_t sqlite_us;
    uint32_t c_json_us;
    uint32_t payload_copy_us;
    int16_t target_tenths;
    char file_name[COFFEE_LOG_NAME_BYTES];
    char error[96];
    uint8_t *bytes;
};

#endif
