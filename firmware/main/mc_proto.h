/*
 * MabCat binary audio frames — must match the server's
 * mabixai/backend/api/protocol.py (aivideo repo) and docs/mabcat/WEBSOCKET_PROTOCOL.md.
 *
 *   offset size  field
 *   0      2     magic  "MC"
 *   2      1     version (1)
 *   3      1     kind   1 = microphone (robot -> server), 2 = TTS (server -> robot)
 *   4      4     stream_id  uint32 little-endian
 *   8      4     sequence   uint32 little-endian, starts at 0, +1 per frame
 *   12     ...   payload: PCM s16le
 *
 * Pure C with no ESP-IDF dependency, so it can be unit-tested on a PC (firmware/test/).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MC_FRAME_VERSION     1
#define MC_FRAME_KIND_MIC    1
#define MC_FRAME_KIND_TTS    2
#define MC_FRAME_HEADER_SIZE 12

typedef struct {
    uint8_t kind;
    uint32_t stream_id;
    uint32_t seq;
    const uint8_t *payload;
    size_t payload_len;
} mc_frame_t;

/* Write a 12-byte header to out (must have room for MC_FRAME_HEADER_SIZE bytes). Returns 12. */
size_t mc_frame_write_header(uint8_t *out, uint8_t kind, uint32_t stream_id, uint32_t seq);

/* Parse a received frame. Returns false if it is too short or has the wrong magic/version. */
bool mc_frame_parse(const uint8_t *buf, size_t len, mc_frame_t *out);

#ifdef __cplusplus
}
#endif
