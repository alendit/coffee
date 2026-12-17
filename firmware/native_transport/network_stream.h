#ifndef COFFEE_NETWORK_STREAM_H
#define COFFEE_NETWORK_STREAM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_NETWORK_BLOCK_BYTES (64 * 1024)

#define COFFEE_STREAM_WAIT 1U
#define COFFEE_STREAM_READ 2U
#define COFFEE_STREAM_SELECT 3U
#define COFFEE_STREAM_SEND 4U
#define COFFEE_STREAM_DONE 5U

#ifdef __cplusplus
struct StreamRead {
    int32_t slot;
    uint32_t offset;
    uint32_t length;
};
extern "C" {
bool coffee_body_begin(size_t prefix, uint32_t total);
void coffee_body_task(void *);
int32_t coffee_body_io(uint8_t op, StreamRead &read, uint64_t &now);
bool coffee_body_wait();
bool coffee_body_hold(int32_t slot);
int32_t coffee_body_release();
int32_t coffee_body_stop();
const char *coffee_body_finish();
}
#endif

/* One borrowed TCP body at a time. The caller owns the socket until finish.
 * next/release hand out bounded buffers; finish joins the producer on all paths.
 * This module knows nothing about HTTP, OTA identities, files or checksums. */
bool coffee_network_stream_start(int socket_fd, const uint8_t *prefix,
                                 size_t prefix_bytes, uint32_t body_bytes);
bool coffee_network_stream_next(const uint8_t **bytes, size_t *length);
void coffee_network_stream_release(void);
const char *coffee_network_stream_finish(void);
#endif
