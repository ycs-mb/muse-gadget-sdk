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

// Runs one boot of identity.c's SDK token loading. argv: the token saved by an
// earlier build ("" for none), and "fail" to make the save fail. Prints the
// token in use, then the saved one.

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "config_store.h"
#include "esp_mac.h"
#include "identity.h"

static char s_saved[128];
static bool s_fail_save;
static int s_saves;

esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type) {
    (void)type;
    memset(mac, 0, 6);
    return ESP_OK;
}

// Like nvs_get_str: a value that doesn't fit is an error.
bool config_get_str(const char *key, char *out, size_t buf_size) {
    if (strcmp(key, "sdk_token") != 0 || !s_saved[0] || strlen(s_saved) >= buf_size) return false;
    strcpy(out, s_saved);
    return true;
}

bool config_set_str(const char *key, const char *value) {
    s_saves++;
    if (s_fail_save || strcmp(key, "sdk_token") != 0) return false;
    snprintf(s_saved, sizeof(s_saved), "%s", value);
    return true;
}

int main(int argc, char **argv) {
    snprintf(s_saved, sizeof(s_saved), "%s", argc > 1 ? argv[1] : "");
    s_fail_save = argc > 2 && strcmp(argv[2], "fail") == 0;
    identity_load_sdk_token();
    const char *token = identity_sdk_token();
    printf("%s|%s|%d\n", token ? token : "(none)", s_saved, s_saves);
    return 0;
}
