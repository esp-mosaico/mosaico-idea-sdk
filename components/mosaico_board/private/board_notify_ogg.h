/* Single serial, contiguous pages, bounded logical packets. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    uint32_t serial;
    uint32_t page;
    uint32_t packets;
    bool eos;
    size_t used;
    uint8_t packet[2048];
} board_ogg_state_t;

typedef bool (*board_ogg_packet_fn)(void *ctx, const uint8_t *packet, size_t length, unsigned duration_ms);

static inline uint32_t board_ogg_u32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t board_ogg_crc(const uint8_t *p, size_t length)
{
    uint32_t crc = 0;
    for (size_t i = 0; i < length; ++i) {
        crc ^= (uint32_t)((i >= 22 && i < 26) ? 0 : p[i]) << 24;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc << 1) ^ ((crc & 0x80000000u) ? 0x04c11db7u : 0);
    }
    return crc;
}

static inline unsigned board_opus_duration(const uint8_t *p, size_t len)
{
    if (!len || (p[0] & 4)) return 0;
    unsigned code = p[0] & 3;
    unsigned count = !code ? 1 : code < 3 ? 2 : len > 1 ? p[1] & 63 : 0;
    unsigned config = p[0] >> 3;
    unsigned quarters = config >= 16 ? 10u << (config & 3) :
                        config >= 12 ? 40u << (config & 1) :
                        (config & 3) == 3 ? 240 : 40u << (config & 3);
    quarters *= count;
    return quarters <= 480 && quarters % 4 == 0 ? quarters / 4 : 0;
}

static inline bool board_ogg_page(board_ogg_state_t *s, const uint8_t *p, size_t len,
                                  board_ogg_packet_fn consume, void *ctx)
{
    if (s->eos || len < 27 || memcmp(p, "OggS", 4) || p[4] || (p[5] & ~7) ||
        len < 27u + p[26] || !!(p[5] & 1) != !!s->used || !!(p[5] & 2) != !s->page ||
        board_ogg_u32(p + 18) != s->page || board_ogg_crc(p, len) != board_ogg_u32(p + 22))
        return false;
    if (!s->page) s->serial = board_ogg_u32(p + 14);
    if (board_ogg_u32(p + 14) != s->serial) return false;
    s->page++;
    size_t off = 27 + p[26];
    for (size_t i = 0; i < p[26]; ++i) {
        size_t n = p[27 + i];
        if (off + n > len || s->used + n > sizeof s->packet) return false;
        memcpy(s->packet + s->used, p + off, n);
        off += n;
        s->used += n;
        if (n == 255) continue;
        if (!s->packets) {
            if (s->used != 19 || memcmp(s->packet, "OpusHead", 8) || s->packet[8] != 1 ||
                s->packet[9] != 1 || s->packet[18] != 0) return false;
        } else if (s->packets == 1) {
            if (s->used < 16 || memcmp(s->packet, "OpusTags", 8)) return false;
        } else {
            unsigned ms = board_opus_duration(s->packet, s->used);
            if (!ms || !consume(ctx, s->packet, s->used, ms)) return false;
        }
        s->packets++;
        s->used = 0;
    }
    s->eos = p[5] & 4;
    return off == len && (!s->eos || (!s->used && s->packets > 2));
}
