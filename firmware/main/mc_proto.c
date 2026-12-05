#include "mc_proto.h"

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

size_t mc_frame_write_header(uint8_t *out, uint8_t kind, uint32_t stream_id, uint32_t seq)
{
    out[0] = 'M';
    out[1] = 'C';
    out[2] = MC_FRAME_VERSION;
    out[3] = kind;
    put_u32le(out + 4, stream_id);
    put_u32le(out + 8, seq);
    return MC_FRAME_HEADER_SIZE;
}

bool mc_frame_parse(const uint8_t *buf, size_t len, mc_frame_t *out)
{
    if (!buf || !out || len < MC_FRAME_HEADER_SIZE) {
        return false;
    }
    if (buf[0] != 'M' || buf[1] != 'C' || buf[2] != MC_FRAME_VERSION) {
        return false;
    }
    out->kind = buf[3];
    out->stream_id = get_u32le(buf + 4);
    out->seq = get_u32le(buf + 8);
    out->payload = buf + MC_FRAME_HEADER_SIZE;
    out->payload_len = len - MC_FRAME_HEADER_SIZE;
    return true;
}
