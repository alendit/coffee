#ifndef COFFEE_NETWORK_STREAM_H
#define COFFEE_NETWORK_STREAM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define COFFEE_NETWORK_BLOCK_BYTES (64 * 1024)

#ifndef ESP_PLATFORM
#ifdef __cplusplus
extern "C" {
#endif

/* One borrowed TCP body at a time. The caller owns the socket until finish.
 * next/release hand out bounded buffers; finish joins the producer on all paths.
 * This module knows nothing about HTTP, OTA identities, files or checksums. */
bool coffee_network_stream_start(int socket_fd, const uint8_t *prefix,
                                 size_t prefix_bytes, uint32_t body_bytes);
bool coffee_network_stream_next(const uint8_t **bytes, size_t *length);
void coffee_network_stream_release(void);
const char *coffee_network_stream_finish(void);
#ifdef __cplusplus
}
#endif
#endif
#endif
