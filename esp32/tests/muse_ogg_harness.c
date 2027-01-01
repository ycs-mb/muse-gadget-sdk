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

/*
 * Writes an Ogg Opus stream to stdout, for test_muse_ogg.py:
 *   harness <serial> <input rate> <pre-skip> <samples> <sink calls that work> [<packet bytes>:<its samples>...]
 * and says on stderr what each call returned, as "1" or "0".
 */

#include <stdio.h>
#include <stdlib.h>

#include "muse_ogg.h"

static long s_works;

static bool sink(void *ctx, const void *data, size_t len)
{
    return s_works-- > 0 && fwrite(data, 1, len, ctx) == len;
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        return 2;
    }
    static muse_ogg_t ogg;
    s_works = atol(argv[5]);
    fprintf(stderr, "%d", muse_ogg_begin(&ogg, (uint32_t)strtoul(argv[1], NULL, 0), (uint32_t)atol(argv[2]),
                                         (uint16_t)atoi(argv[3]), sink, stdout));
    for (int n = 0; n < argc - 6; n++) {
        unsigned len, samples;
        if (sscanf(argv[6 + n], "%u:%u", &len, &samples) != 2) {
            return 2;
        }
        uint8_t *packet = malloc(len ? len : 1);   /* just its size, for the sanitizer */
        for (unsigned i = 0; i < len; i++) {
            packet[i] = (uint8_t)((unsigned)n * 17 + i);
        }
        fprintf(stderr, "%d", muse_ogg_packet(&ogg, packet, len, samples));
        free(packet);
    }
    fprintf(stderr, "%d", muse_ogg_end(&ogg, strtoull(argv[4], NULL, 0)));
    return 0;
}
