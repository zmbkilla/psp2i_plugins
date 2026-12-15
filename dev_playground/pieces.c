/* MIT License, Copyright (c) 2026 zmbkilla. */
/* Splits a map model's triangle strips into pieces for the game's map builder. */
#include "pieces.h"

#define FN_PIECE_FILL 0x08A81E8Cu

typedef struct {
    const psp2i_api *api;
    uint32_t out, maxp, t0, t1, id;
    float f12;
} ctx;

/* Writes one piece. */
static void emit(ctx *c, uint32_t first, int cnt, uint32_t s3, uint32_t s7, uint32_t s2, uint32_t strip) {
    const psp2i_api *api = c->api;
    const uint32_t args[7] = { first, (uint32_t)cnt, s7, s2, c->out, c->t0, c->t1 };
    const int32_t v = (int32_t)api->call_guest_ex(FN_PIECE_FILL, args, 7, &c->f12, 1);
    if ((int32_t)api->read32(c->maxp) < v) api->write32(c->maxp, (uint32_t)v);
    api->write16(c->out + 14, (uint16_t)(v >> 1));
    api->write8(c->out + 12, (uint8_t)c->id);
    api->write16(c->out + 16, (uint16_t)s3);
    api->write16(c->out + 18, (uint16_t)cnt);
    api->write8(c->out + 13, (uint8_t)strip);
    c->out += 20;
}

/* Whether two vertices have the same position. */
static int same_pos(const psp2i_api *api, uint32_t a, uint32_t b) {
    return api->read16(a) == api->read16(b) && api->read16(a + 2) == api->read16(b + 2) && api->read16(a + 4) == api->read16(b + 4);
}

/* Counts the pieces of a strip list and writes them when an output is given. */
uint32_t pieces_count(const psp2i_api *api, int cap) {
    ctx c;
    c.api = api;
    const uint32_t list = api->arg(0);
    c.id = api->arg(1) & 0xFFFFu;
    c.out = api->arg(2);
    c.maxp = api->arg(3);
    c.t0 = api->arg(4);
    c.t1 = api->arg(5);
    c.f12 = api->fpr(12);
    uint32_t s7 = 0;
    for (int k = 0; k < 4; k++) s7 += api->read8(list + 8 + (uint32_t)k);
    const uint32_t s2 = api->read8(list + 13);
    uint32_t counts = api->read32(list + 16), s4 = api->read32(list + 20);
    const uint32_t nstrips = api->read16(list + 14);
    uint32_t fp = 0;
    for (uint32_t strip = 0; strip < nstrips; strip++, counts += 2) {
        const int32_t n = (int32_t)api->read16(counts);
        const uint32_t start = s4;
        int32_t s3 = 0, s6 = 0;
        const int32_t last = n - 2;
        if (last > 0) {
            do {
                const uint32_t next = s4 + s2;
                const uint32_t pa = s4 + s7, pb = next + s7, pc = s4 + 2u * s2 + s7;
                const int32_t a1 = s6 - s3;
                if (a1 >= cap) {
                    if (c.out) emit(&c, start + (uint32_t)s3 * s2, a1 + 1, (uint32_t)s3, s7, s2, strip);
                    fp++;
                    s3 = s6 - 1;
                } else if (a1 >= 16) {
                    if (same_pos(api, pa, pb)) {
                        if (c.out) emit(&c, start + (uint32_t)s3 * s2, a1 + 1, (uint32_t)s3, s7, s2, strip);
                        fp++;
                        s3 = s6 + 1;
                    } else if (same_pos(api, pb, pc)) {
                        if (c.out) emit(&c, start + (uint32_t)s3 * s2, a1 + 2, (uint32_t)s3, s7, s2, strip);
                        s4 = next;
                        s3 = s6 + 2;
                        fp++;
                        s6++;
                    }
                }
                s6++;
                s4 += s2;
            } while (s6 < last);
        }
        const uint32_t rest = (uint32_t)(n - s3);
        if (rest >= 3) {
            if (c.out) emit(&c, start + (uint32_t)s3 * s2, (int)rest, (uint32_t)s3, s7, s2, strip);
            fp++;
        }
    }
    return fp;
}
