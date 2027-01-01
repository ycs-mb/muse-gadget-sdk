/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "muse_ogg.h"

#include <string.h>

#define FIRST 2
#define LAST 4

static uint32_t crc_add(uint32_t crc, const uint8_t *p, size_t len)
{
    while (len--) {
        crc ^= (uint32_t)*p++ << 24;
        for (int i = 0; i < 8; i++) {
            crc = crc << 1 ^ (crc >> 31 ? 0x04c11db7u : 0);
        }
    }
    return crc;
}

static uint8_t *put(uint8_t *p, uint64_t v, int bytes)
{
    while (bytes--) {
        *p++ = (uint8_t)v;
        v >>= 8;
    }
    return p;
}

/* Writes the packets waiting as a page. */
static bool write_page(muse_ogg_t *o, uint8_t flags, uint64_t granule)
{
    uint8_t h[27 + sizeof(o->lacing)] = "OggS";   /* version 0 */
    h[5] = flags;
    uint8_t *p = put(h + 6, granule, 8);
    p = put(p, o->serial, 4);
    p = put(p, o->page++, 4);
    uint8_t *crc = p;
    p = put(p, 0, 4);
    *p++ = (uint8_t)o->segments;
    memcpy(p, o->lacing, o->segments);
    size_t n = (size_t)(p - h) + o->segments;
    put(crc, crc_add(crc_add(0, h, n), o->body, o->len), 4);
    if (o->sink && (!o->sink(o->ctx, h, n) || (o->len && !o->sink(o->ctx, o->body, o->len)))) {
        o->sink = NULL;
    }
    o->packets = o->segments = 0;
    o->len = 0;
    return o->sink != NULL;
}

static void add_packet(muse_ogg_t *o, const void *packet, size_t len)
{
    memcpy(o->body + o->len, packet, len);
    o->len += len;
    o->packets++;
    for (; len >= 255; len -= 255) {
        o->lacing[o->segments++] = 255;
    }
    o->lacing[o->segments++] = (uint8_t)len;   /* under 255, even 0: the packet ends here */
}

bool muse_ogg_begin(muse_ogg_t *o, uint32_t serial, uint32_t input_rate, uint16_t pre_skip,
                    muse_ogg_sink_t sink, void *ctx)
{
    static const char vendor[] = "muse-gadget";
    o->sink = sink;
    o->ctx = ctx;
    o->serial = serial;
    o->page = 0;
    o->pre_skip = pre_skip;
    o->granule = 0;
    o->packets = o->segments = 0;
    o->len = 0;

    uint8_t head[19] = "OpusHead\x01\x01";   /* version 1, one channel; gain and mapping 0 */
    put(put(head + 10, pre_skip, 2), input_rate, 4);
    add_packet(o, head, sizeof(head));
    if (!write_page(o, FIRST, 0)) {
        return false;
    }
    uint8_t tags[8 + 4 + sizeof(vendor) - 1 + 4] = "OpusTags";   /* ends in "no comments" */
    memcpy(put(tags + 8, sizeof(vendor) - 1, 4), vendor, sizeof(vendor) - 1);
    add_packet(o, tags, sizeof(tags));
    return write_page(o, 0, 0);
}

bool muse_ogg_packet(muse_ogg_t *o, const uint8_t *packet, size_t len, uint32_t samples)
{
    if (!o->sink || !len || len > MUSE_OGG_PACKET_MAX) {
        return false;
    }
    /* A full page waits for the next packet: the last page has to be marked and can't be empty. */
    if (o->packets == MUSE_OGG_PAGE_PACKETS && !write_page(o, 0, o->granule)) {
        return false;
    }
    add_packet(o, packet, len);
    o->granule += samples;
    return true;
}

bool muse_ogg_end(muse_ogg_t *o, uint64_t samples)
{
    uint64_t end = o->pre_skip + samples;
    return o->sink && write_page(o, LAST, end < o->granule ? end : o->granule);
}
