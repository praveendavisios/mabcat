/*
 * Host test for main/mc_proto.c (the binary audio frame header).
 *   ./test_mc_proto                 run the unit tests
 *   ./test_mc_proto pack K S Q HEX  print a frame as hex      (used by check_server_compat.py)
 *   ./test_mc_proto parse HEX       print "kind stream seq payloadhex"
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mc_proto.h"

static int s_fail;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            s_fail++;                                                  \
        }                                                              \
    } while (0)

static size_t from_hex(const char *hex, uint8_t *out, size_t cap)
{
    size_t n = 0;
    for (; hex[0] && hex[1] && n < cap; hex += 2) {
        unsigned v;
        sscanf(hex, "%2x", &v);
        out[n++] = (uint8_t)v;
    }
    return n;
}

static void print_hex(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        printf("%02x", p[i]);
    }
}

static void unit_tests(void)
{
    uint8_t buf[64];

    /* header layout: "MC", version 1, kind, stream_id LE, seq LE */
    CHECK(mc_frame_write_header(buf, MC_FRAME_KIND_MIC, 0x01020304u, 0xA0B0C0D0u) == 12);
    const uint8_t expect[12] = {'M', 'C', 1, 1, 0x04, 0x03, 0x02, 0x01, 0xD0, 0xC0, 0xB0, 0xA0};
    CHECK(memcmp(buf, expect, 12) == 0);

    /* round trip with payload */
    mc_frame_write_header(buf, MC_FRAME_KIND_TTS, 7, 42);
    memcpy(buf + 12, "\x01\x02\x03\x04", 4);
    mc_frame_t f;
    CHECK(mc_frame_parse(buf, 16, &f));
    CHECK(f.kind == MC_FRAME_KIND_TTS && f.stream_id == 7 && f.seq == 42);
    CHECK(f.payload == buf + 12 && f.payload_len == 4);

    /* header only: valid, empty payload */
    CHECK(mc_frame_parse(buf, 12, &f) && f.payload_len == 0);

    /* max values */
    mc_frame_write_header(buf, MC_FRAME_KIND_MIC, 0xFFFFFFFFu, 0xFFFFFFFFu);
    CHECK(mc_frame_parse(buf, 12, &f) && f.stream_id == 0xFFFFFFFFu && f.seq == 0xFFFFFFFFu);

    /* rejects */
    CHECK(!mc_frame_parse(buf, 11, &f));          /* too short */
    CHECK(!mc_frame_parse(NULL, 12, &f));
    buf[0] = 'X';
    CHECK(!mc_frame_parse(buf, 12, &f));          /* bad magic */
    buf[0] = 'M';
    buf[2] = 2;
    CHECK(!mc_frame_parse(buf, 12, &f));          /* unknown version */
}

int main(int argc, char **argv)
{
    static uint8_t buf[65536];
    if (argc == 6 && !strcmp(argv[1], "pack")) {
        size_t hdr = mc_frame_write_header(buf, (uint8_t)strtoul(argv[2], NULL, 0), (uint32_t)strtoul(argv[3], NULL, 0),
                                           (uint32_t)strtoul(argv[4], NULL, 0));
        size_t n = from_hex(argv[5], buf + hdr, sizeof(buf) - hdr);
        print_hex(buf, hdr + n);
        printf("\n");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "parse")) {
        size_t n = from_hex(argv[2], buf, sizeof(buf));
        mc_frame_t f;
        if (!mc_frame_parse(buf, n, &f)) {
            printf("invalid\n");
            return 0;
        }
        printf("%u %u %u ", f.kind, (unsigned)f.stream_id, (unsigned)f.seq);
        print_hex(f.payload, f.payload_len);
        printf("\n");
        return 0;
    }
    unit_tests();
    if (s_fail) {
        printf("FAILED: %d check(s)\n", s_fail);
        return 1;
    }
    printf("mc_proto: all unit tests passed\n");
    return 0;
}
