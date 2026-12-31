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

/* No network: the harness marks the session connected and stands in for the VM. */
#pragma once

#include <sys/types.h>

#include "esp_err.h"

#define ESP_TLS_ERR_SSL_WANT_READ (-0x6900)
#define ESP_TLS_ERR_SSL_WANT_WRITE (-0x6880)

typedef struct esp_tls esp_tls_t;
typedef struct {
    esp_err_t (*crt_bundle_attach)(void *);
    int timeout_ms;
} esp_tls_cfg_t;

static inline esp_tls_t *esp_tls_init(void) { return nullptr; }
static inline int esp_tls_conn_new_sync(const char *, int, int, const esp_tls_cfg_t *, esp_tls_t *) { return -1; }
static inline ssize_t esp_tls_conn_write(esp_tls_t *, const void *, size_t) { return -1; }
static inline ssize_t esp_tls_conn_read(esp_tls_t *, void *, size_t) { return -1; }
static inline int esp_tls_conn_destroy(esp_tls_t *) { return 0; }
static inline esp_err_t esp_tls_get_conn_sockfd(esp_tls_t *, int *) { return ESP_FAIL; }
