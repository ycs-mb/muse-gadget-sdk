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

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Writes an Ogg Opus stream (RFC 7845), mono, as the packets come: any player
 * or transcriber opens the result as a .opus file, even one cut short. Counts
 * are in 48 kHz samples, as Ogg Opus does at every input rate.
 */

#define MUSE_OGG_PAGE_PACKETS 16      /* with 60 ms packets, about a second */
#define MUSE_OGG_PACKET_MAX 400       /* 60 ms at over 50 kbit/s */

typedef bool (*muse_ogg_sink_t)(void *ctx, const void *data, size_t len);

typedef struct {
    muse_ogg_sink_t sink;
    void *ctx;
    uint32_t serial, page;
    uint16_t pre_skip;
    uint64_t granule;           /* samples in so far, the pre-skip included */
    int packets;                /* waiting in the page */
    size_t len;
    uint8_t lacing[MUSE_OGG_PAGE_PACKETS * (MUSE_OGG_PACKET_MAX / 255 + 1)];
    int segments;
    uint8_t body[MUSE_OGG_PAGE_PACKETS * MUSE_OGG_PACKET_MAX];
} muse_ogg_t;

/* Writes the two header pages. All return false once the sink has. */
bool muse_ogg_begin(muse_ogg_t *o, uint32_t serial, uint32_t input_rate, uint16_t pre_skip,
                    muse_ogg_sink_t sink, void *ctx);
bool muse_ogg_packet(muse_ogg_t *o, const uint8_t *packet, size_t len, uint32_t samples);
/* The last page; `samples` is the real length, so padding in the last packet isn't played. */
bool muse_ogg_end(muse_ogg_t *o, uint64_t samples);
