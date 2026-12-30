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

#include <stdint.h>

/*
 * What a painted-face renderer (avatar/sheldon_face.c) adds to muse_pixel.h.
 * It isn't a square grid blown up: it has its own screen size, draws on a flat
 * background and says itself which parts of a frame changed. muse_ui.c uses
 * this when the build defines MUSE_FACE.
 */

typedef enum {
    MUSE_FACE_NEUTRAL,
    MUSE_FACE_HAPPY,
    MUSE_FACE_PROUD,
    MUSE_FACE_LISTENING,
    MUSE_FACE_THINKING,
    MUSE_FACE_PONDERING,
    MUSE_FACE_SPEAKING,
    MUSE_FACE_CONFUSED,
    MUSE_FACE_ANNOYED,
    MUSE_FACE_SLEEPING,
    MUSE_FACE_CELEBRATING,
    MUSE_FACE_WINK,
    MUSE_FACE_SMUG,
    MUSE_FACE_SKEPTICAL,
    MUSE_FACE_BORED,
    MUSE_FACE_LOVE,
    MUSE_FACE_DIZZY,
    MUSE_FACE_LAUGHING,
    MUSE_FACE_SAD,
    MUSE_FACE_COUNT,
} muse_face_t;

typedef struct {
    int16_t x, y, w, h;
} muse_face_rect_t;

#define MUSE_FACE_RECTS_MAX 2

/* The face's size on screen; muse_pixel_scale() draws within it. */
void muse_face_size(int *w, int *h);

/* The screen colour around the face, as 0xRRGGBB. */
uint32_t muse_face_background(void);

/* What muse_pixel_render() has changed since the last call, within the face. */
int muse_face_dirty(muse_face_rect_t out[MUSE_FACE_RECTS_MAX]);

/* The expression of the last rendered frame. */
muse_face_t muse_face_expression(void);
