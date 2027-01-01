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

/* Enough of cJSON to read events the harness builds itself. Nothing is parsed:
 * its acks have no fields to read. */
#pragma once

#include <stddef.h>
#include <string.h>

typedef struct cJSON {
    struct cJSON *next;
    struct cJSON *child;
    double valuedouble;
    char *valuestring;
    char *string;
} cJSON;
typedef struct { void *(*malloc_fn)(size_t); void (*free_fn)(void *); } cJSON_Hooks;

static inline void cJSON_InitHooks(cJSON_Hooks *) { }
static inline cJSON *cJSON_Parse(const char *) { return nullptr; }
static inline cJSON *cJSON_ParseWithLength(const char *, size_t) { return nullptr; }
static inline cJSON *cJSON_CreateObject(void) { return nullptr; }
static inline cJSON *cJSON_AddStringToObject(cJSON *, const char *, const char *) { return nullptr; }
static inline cJSON *cJSON_GetObjectItem(const cJSON *object, const char *name)
{
    cJSON *item = object ? object->child : nullptr;
    while (item && strcmp(item->string, name)) {
        item = item->next;
    }
    return item;
}
static inline char *cJSON_GetStringValue(const cJSON *item) { return item ? item->valuestring : nullptr; }
static inline char *cJSON_PrintUnformatted(const cJSON *) { return nullptr; }
static inline void cJSON_Delete(cJSON *) { }
static inline void cJSON_free(void *) { }
static inline int cJSON_IsObject(const cJSON *) { return 0; }
static inline int cJSON_IsNumber(const cJSON *) { return 0; }
static inline int cJSON_IsFalse(const cJSON *) { return 0; }
