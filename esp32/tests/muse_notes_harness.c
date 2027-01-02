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

/* muse_notes.c against a receiver that answers as told, for test_muse_notes.py.
 * The store, the Ogg writer and the settings are the real ones. Nothing runs at
 * once: the harness calls what the two tasks would. */
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <time.h>

#include "lwip/netdb.h"
#include "nvs_flash.h"

static time_t s_now;
#define time(t) ((void)(t), s_now)
#define getaddrinfo fake_getaddrinfo
#define freeaddrinfo(a) ((void)(a))
static int fake_getaddrinfo(const char *host, const char *port, const struct addrinfo *hints, struct addrinfo **out);

#include "../components/muse/muse_notes.c"

#undef time
#undef getaddrinfo
#undef freeaddrinfo

#define CHECK(x)                                                                                  \
    do {                                                                                          \
        if (!(x)) {                                                                               \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                               \
            exit(1);                                                                              \
        }                                                                                         \
    } while (0)

#define URL "https://mac.local:8443/notes"
#define TOKEN "test-token"
#define ROOM (16 * MUSE_NOTE_SECTOR)

/* ---- The flash ---- */

static uint8_t *s_mem;
static esp_partition_t s_part = { .address = PARTITION_AT, .size = ROOM };
static bool s_in_table = true;
static int s_registered;
static bool s_no_room;
static bool s_flash_fails;
static bool s_flash_stuck;     /* takes writes and erases, and does nothing */

const esp_partition_t *esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype,
                                                const char *label)
{
    CHECK(type == ESP_PARTITION_TYPE_DATA && subtype == 0x42 && !strcmp(label, "notes"));
    return s_in_table ? &s_part : NULL;
}

esp_err_t esp_partition_register_external(esp_flash_t *chip, size_t offset, size_t size, const char *label,
                                          esp_partition_type_t type, esp_partition_subtype_t subtype,
                                          const esp_partition_t **out)
{
    CHECK(!chip && type == ESP_PARTITION_TYPE_DATA);
    s_registered++;
    if (s_no_room) {
        return ESP_ERR_INVALID_ARG;   /* IDF's answer to an overlap */
    }
    printf("%s 0x%x 0x%zx %zu\n", label, subtype, offset, size);
    *out = &s_part;
    return ESP_OK;
}

esp_err_t esp_partition_read(const esp_partition_t *p, size_t at, void *buf, size_t len)
{
    CHECK(at + len <= p->size);
    memcpy(buf, s_mem + at, len);
    return ESP_OK;
}

esp_err_t esp_partition_write(const esp_partition_t *p, size_t at, const void *buf, size_t len)
{
    CHECK(at + len <= p->size);
    for (size_t i = 0; i < len && !s_flash_stuck; i++) {
        s_mem[at + i] &= ((const uint8_t *)buf)[i];
    }
    return s_flash_fails ? ESP_FAIL : ESP_OK;
}

esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t at, size_t len)
{
    CHECK(at + len <= p->size);
    memset(s_mem + at, 0xff, s_flash_stuck ? 0 : len);
    return ESP_OK;
}

/* ---- Settings storage ---- */

static struct { char key[16], value[2048]; } s_nvs_items[24];

static char *nvs_item(const char *key, bool make)
{
    for (size_t i = 0; i < sizeof(s_nvs_items) / sizeof(s_nvs_items[0]); i++) {
        if (!strcmp(s_nvs_items[i].key, key)) {
            return s_nvs_items[i].value;
        }
        if (!s_nvs_items[i].key[0]) {
            if (!make) {
                return NULL;
            }
            CHECK(strlen(key) < sizeof(s_nvs_items[i].key));   /* NVS's own limit */
            strcpy(s_nvs_items[i].key, key);
            return s_nvs_items[i].value;
        }
    }
    abort();
}

esp_err_t nvs_flash_init(void) { return ESP_OK; }
esp_err_t nvs_flash_erase(void) { return ESP_OK; }
esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out)
{
    (void)name;
    (void)mode;
    *out = 1;
    return ESP_OK;
}
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len)
{
    (void)h;
    const char *v = nvs_item(key, false);
    if (!v || strlen(v) >= *len) {
        return ESP_ERR_NOT_FOUND;
    }
    strcpy(out, v);
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *v)
{
    (void)h;
    strcpy(nvs_item(key, true), v);
    return ESP_OK;
}
static uint8_t s_blob[4000];
static size_t s_blob_len;
static esp_err_t s_nvs_error = ESP_OK;
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    (void)h;
    CHECK(!strcmp(key, "note"));
    if (!s_blob_len || s_blob_len > *len) {
        return ESP_ERR_NOT_FOUND;
    }
    memcpy(out, s_blob, *len = s_blob_len);
    return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *v, size_t len)
{
    (void)h;
    CHECK(!strcmp(key, "note") && len <= sizeof(s_blob));
    if (s_nvs_error == ESP_OK) {
        memcpy(s_blob, v, s_blob_len = len);
    }
    return s_nvs_error;
}
esp_err_t nvs_get_u16(nvs_handle_t h, const char *key, uint16_t *out)
{
    (void)h;
    const char *v = nvs_item(key, false);
    if (!v) {
        return ESP_ERR_NOT_FOUND;
    }
    *out = (uint16_t)atoi(v);
    return ESP_OK;
}
esp_err_t nvs_set_u16(nvs_handle_t h, const char *key, uint16_t n)
{
    (void)h;
    sprintf(nvs_item(key, true), "%u", n);
    return ESP_OK;
}
esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out)
{
    uint16_t n;
    esp_err_t err = nvs_get_u16(h, key, &n);
    if (err == ESP_OK) {
        *out = (uint8_t)n;
    }
    return err;
}
esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t n) { return nvs_set_u16(h, key, n); }

/* ---- Tasks, time and the network ---- */

static int64_t s_time_us;
static int s_notified;
static TaskHandle_t s_tasks[2];
static jmp_buf s_waits;
static TickType_t s_wait;
static bool s_wifi = true;
static esp_event_handler_t s_on_ip;
static int s_loop_missing, s_clock_started;

int64_t esp_timer_get_time(void) { return s_time_us; }
size_t muse_sim_strlcpy(char *dst, const char *src, size_t cap)
{
    return (size_t)snprintf(dst, cap, "%s", src);
}
bool muse_link_wifi_get(char *ssid, char *pass) { (void)ssid, (void)pass; return false; }
bool muse_link_wifi_set(const char *ssid, const char *pass) { (void)ssid, (void)pass; return false; }
void muse_state_nudge(void) { }
bool muse_wifi_connected(void) { return s_wifi; }
void esp_log_write(esp_log_level_t level, const char *tag, const char *format, ...)
{
    (void)level;
    (void)tag;
    char line[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    CHECK(!strstr(line, TOKEN));
}
const char *esp_err_to_name(esp_err_t err) { return err == ESP_OK ? "ESP_OK" : "ESP_FAIL"; }
void esp_error_check_failed(esp_err_t err, const char *file, int line, const char *function, const char *expression)
{
    (void)err, (void)file, (void)line, (void)function, (void)expression;
    abort();
}
void *heap_caps_malloc(size_t size, uint32_t caps) { (void)caps; return malloc(size); }
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps) { (void)caps; return calloc(n, size); }

SemaphoreHandle_t xSemaphoreCreateMutex(void) { return calloc(1, sizeof(StaticSemaphore_t)); }
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return calloc(1, sizeof(StaticSemaphore_t)); }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks)
{
    (void)ticks;
    CHECK(s->count == 0);   /* nobody else could give it back */
    s->count = 1;
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    s->count = 0;
    return pdTRUE;
}

BaseType_t xTaskCreatePinnedToCoreWithCaps(void (*body)(void *), const char *name, uint32_t stack, void *arg,
                                           UBaseType_t priority, TaskHandle_t *out, int core, uint32_t caps)
{
    (void)body, (void)name, (void)stack, (void)arg, (void)priority, (void)core, (void)caps;
    *out = calloc(1, sizeof(int));
    s_tasks[s_tasks[0] != NULL] = *out;
    return pdPASS;
}
BaseType_t xTaskNotifyGive(TaskHandle_t task)
{
    s_notified += task == s_sender;
    return pdPASS;
}
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks)
{
    (void)clear;
    if (s_notified) {
        s_notified = 0;
        return 1;
    }
    s_wait = ticks;
    longjmp(s_waits, 1);
}
esp_err_t esp_event_handler_register(esp_event_base_t base, int32_t id, esp_event_handler_t handler, void *arg)
{
    (void)base, (void)id, (void)arg;
    if (s_loop_missing-- > 0) {
        return ESP_ERR_INVALID_STATE;
    }
    s_on_ip = handler;
    return ESP_OK;
}
esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config)
{
    (void)config;
    s_clock_started++;
    return ESP_OK;
}
void esp_fill_random(void *buf, size_t len)
{
    static uint8_t next;
    next++;
    for (size_t i = 0; i < len; i++) {
        ((uint8_t *)buf)[i] = (uint8_t)(next * 16 + i);
    }
}

int mbedtls_base64_decode(unsigned char *dst, size_t dlen, size_t *olen, const unsigned char *src, size_t slen)
{
    /* Enough for "Y2VydA==", "cert". */
    if (slen != 8 || dlen < 4 || memcmp(src, "Y2VydA==", 8) != 0) {
        return -1;
    }
    memcpy(dst, "cert", 4);
    *olen = 4;
    return 0;
}

/* ---- The microphone: what a recording hears is made as the recorder asks for it ---- */

struct fake_stream { uint8_t *data; size_t cap, len; };
static size_t s_to_come;    /* samples */
static bool s_will_keep;

StreamBufferHandle_t xStreamBufferCreateWithCaps(size_t cap, size_t trigger, uint32_t caps)
{
    (void)trigger, (void)caps;
    struct fake_stream *s = calloc(1, sizeof(*s));
    s->data = malloc(cap);
    s->cap = cap;
    return s;
}
size_t xStreamBufferSpacesAvailable(StreamBufferHandle_t s) { return s->cap - s->len; }
size_t xStreamBufferSend(StreamBufferHandle_t s, const void *data, size_t n, TickType_t ticks)
{
    (void)ticks;
    CHECK(n <= s->cap - s->len);
    memcpy(s->data + s->len, data, n);
    s->len += n;
    return n;
}
size_t xStreamBufferReceive(StreamBufferHandle_t s, void *out, size_t n, TickType_t ticks)
{
    if (!s->len && ticks) {
        static const int16_t quiet[320];
        size_t frames = s_to_come < 320 ? s_to_come : 320;
        if (!frames) {
            s_keep = s_will_keep;
            s_stop = true;
            return 0;
        }
        s_to_come -= frames;
        muse_notes_audio(quiet, frames);
    }
    n = n < s->len ? n : s->len;
    memcpy(out, s->data, n);
    memmove(s->data, s->data + n, s->len -= n);
    return n;
}

/* Each packet carries its number, and is as long as a real one. */
struct OpusEncoder { uint32_t frames; bool fails; };
static OpusEncoder s_opus;
OpusEncoder *opus_encoder_create(opus_int32 rate, int channels, int application, int *error)
{
    CHECK(rate == 16000 && channels == 1 && application == OPUS_APPLICATION_VOIP);
    *error = OPUS_OK;
    return &s_opus;
}
int opus_encoder_ctl(OpusEncoder *e, int request, ...)
{
    va_list args;
    va_start(args, request);
    if (request == OPUS_RESET_STATE) {
        e->frames = 0;
    } else if (request == 4027) {
        *va_arg(args, opus_int32 *) = 104;
    }
    va_end(args);
    return OPUS_OK;
}
opus_int32 opus_encode(OpusEncoder *e, const int16_t *pcm, int frames, unsigned char *out, opus_int32 max)
{
    (void)pcm;
    CHECK(frames == FRAME && max >= 120);
    memset(out, 0xa5, 120);
    memcpy(out, &e->frames, 4);
    e->frames++;
    return e->fails ? -3 : 120;
}
const char *opus_strerror(int error) { (void)error; return "fake"; }

/* ---- The receiver ---- */

static const char *s_address = "192.168.1.20";   /* NULL: nobody has that name here */

static int fake_getaddrinfo(const char *host, const char *port, const struct addrinfo *hints, struct addrinfo **out)
{
    (void)hints;
    static struct sockaddr_in v4;
    static struct sockaddr_in6 v6;
    static struct addrinfo a;
    CHECK(!strcmp(host, "mac.local") && !port);
    if (!s_address) {
        return EAI_NONAME;
    }
    memset(&a, 0, sizeof(a));
    if (inet_pton(AF_INET, s_address, &v4.sin_addr) == 1) {
        v4.sin_family = AF_INET;
        a.ai_addr = (struct sockaddr *)&v4;
    } else {
        CHECK(inet_pton(AF_INET6, s_address, &v6.sin6_addr) == 1);
        v6.sin6_family = AF_INET6;
        a.ai_addr = (struct sockaddr *)&v6;
    }
    *out = &a;
    return 0;
}

/* In the "wire" test the request goes to test_muse_notes.py, and its answer comes back. */
static bool s_wire;

typedef struct {
    int status;             /* 0: it can't be reached */
    const char *answer;     /* NULL: what Sheldon's receiver says of a new note */
    int cut_at;             /* hangs up after this many bytes, if not 0 */
    void (*meanwhile)(void);    /* halfway through the note */
} answer_t;

static answer_t s_answers[16];
static int s_answers_n, s_requests;
struct fake_http {
    int declared, got;
    char headers[1024];
    char id[40];
    answer_t a;
    bool closed;
} s_http;
static uint8_t s_body[1 << 20];

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    CHECK(!strcmp(config->url, URL) && config->method == HTTP_METHOD_POST && config->timeout_ms > 0);
    /* Its certificate, and its alone. */
    CHECK(config->cert_len == 4 && !memcmp(config->cert_pem, "cert", 4) && config->skip_cert_common_name_check);
    memset(&s_http, 0, sizeof(s_http));
    if (s_wire) {
        s_http.a.status = 1;
        s_requests++;
        return &s_http;
    }
    CHECK(s_requests < s_answers_n);
    s_http.a = s_answers[s_requests++];
    return &s_http;
}
esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    size_t n = strlen(c->headers);
    snprintf(c->headers + n, sizeof(c->headers) - n, "%s: %s\n", key, value);
    if (!strcmp(key, "X-Note-Id")) {
        strcpy(c->id, value);
    }
    return ESP_OK;
}
esp_err_t esp_http_client_open(esp_http_client_handle_t c, int write_len)
{
    c->declared = write_len;
    return c->a.status ? ESP_OK : ESP_FAIL;
}
int esp_http_client_write(esp_http_client_handle_t c, const char *data, int len)
{
    if (c->a.cut_at && c->got + len > c->a.cut_at) {
        return -1;
    }
    if (c->a.meanwhile && c->got >= c->declared / 2) {
        void (*f)(void) = c->a.meanwhile;
        c->a.meanwhile = NULL;
        f();
    }
    int n = len > 1000 ? 1000 : len;   /* it may take less than it's given */
    memcpy(s_body + c->got, data, (size_t)n);
    c->got += n;
    return n;
}
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c)
{
    CHECK(c->got == c->declared || c->a.cut_at);   /* or it would wait for the rest */
    if (s_wire) {
        static char line[1024];
        printf("%sContent-Length: %d\n\n", c->headers, c->declared);
        fwrite(s_body, 1, (size_t)c->got, stdout);
        fflush(stdout);
        CHECK(fgets(line, sizeof(line), stdin));
        c->a.status = (int)strtol(line, (char **)&c->a.answer, 10);
    }
    return c->a.status < 0 ? -1 : 0;
}
int esp_http_client_get_status_code(esp_http_client_handle_t c) { return c->a.status; }
int esp_http_client_read_response(esp_http_client_handle_t c, char *buf, int len)
{
    char out[1024];
    if (c->a.answer) {
        snprintf(out, sizeof(out), "%s", c->a.answer);
    } else {
        snprintf(out, sizeof(out), "{\"status\": \"saved\", \"note_id\": \"%s\", \"bytes\": %d, \"sha256\": \"%064d\"}",
                 c->id, c->got, 0);
    }
    int n = (int)strlen(out) < len ? (int)strlen(out) : len;
    memcpy(buf, out, (size_t)n);
    return n;
}
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    CHECK(!c->closed);
    c->closed = true;
    return ESP_OK;
}

/* ---- Tests ---- */

static char s_buf[CHUNK];
static uint32_t s_backoff = BACKOFF_MIN_MS;

static void set_up(void)
{
    s_mem = malloc(ROOM);
    memset(s_mem, 0xff, ROOM);
    CHECK(muse_settings_init() == ESP_OK);
    muse_settings_set_note_cert("Y2Vy", false);
    muse_settings_set_note_cert("dA==", true);
    muse_settings_set_note_token(TOKEN);
    CHECK(!muse_settings_notes_set_up());
    CHECK(muse_settings_set_note_url(URL) == ESP_OK && muse_settings_notes_set_up());
    CHECK(muse_notes_start() == ESP_OK);
    CHECK(!muse_notes_begin());   /* the flash hasn't been looked at yet */
    mount();
}

static muse_notes_saved_t record_ms(int ms, bool keep)
{
    CHECK(!muse_notes_unsaved() && !muse_notes_saving());
    CHECK(muse_notes_begin());
    CHECK(muse_notes_unsaved() && !muse_notes_saving());
    s_to_come = (size_t)ms * 16;
    s_will_keep = keep;
    s_whole = true;
    muse_notes_saved_t saved = record_note();
    CHECK(muse_notes_unsaved());   /* only muse_notes_end() settles it */
    s_saved = saved;
    s_done->count = 0;
    CHECK(muse_notes_end(keep, true) == saved);
    CHECK(!muse_notes_unsaved() && !muse_notes_saving());
    s_done->count = 0;
    return saved;
}

static muse_notes_status_t status(void)
{
    muse_notes_status_t st;
    muse_notes_status(&st);
    return st;
}

static void answer(int code)
{
    s_answers[s_answers_n++] = (answer_t){ .status = code };
}

static void test_note(void)
{
    set_up();
    s_now = 1798803960;   /* 2027-01-01 11:46:00 UTC */
    CHECK(record_ms(7300, true));
    CHECK(status().waiting == 1 && status().waiting_ms == 7300 && s_notified);
    answer(200);
    CHECK(send_all(s_buf, &s_backoff) == portMAX_DELAY);
    CHECK(s_requests == 1 && s_http.closed && s_http.got == s_http.declared);
    CHECK(strcmp(s_http.headers, "Authorization: Bearer " TOKEN "\n"
                                 "Content-Type: audio/ogg\n"
                                 "X-Note-Id: 101112131415161718191a1b1c1d1e1f\n"
                                 "X-Note-Duration-Ms: 7300\n"
                                 "X-Note-Timestamp: 1798803960\n") == 0);
    /* Every frame is there, in order, and the length is exact. */
    uint32_t frames = 0;
    uint64_t end = 0;
    for (int at = 0, page = 0; at < s_http.got; page++) {
        const uint8_t *p = s_body + at;
        CHECK(!memcmp(p, "OggS", 4));
        int segments = p[26], len = 0;
        for (int i = 0; i < segments; i++) {
            if (page >= 2) {
                uint32_t k;
                memcpy(&k, p + 27 + segments + len, 4);
                CHECK(k == frames++ && p[27 + i] == 120);
            }
            len += p[27 + i];
        }
        memcpy(&end, p + 6, 8);
        at += 27 + segments + len;
    }
    CHECK(frames == 122 && end == (7300 * 16 + 104) * 3);
    CHECK(status().waiting == 0 && status().delivered == 1 && status().send == MUSE_NOTES_IDLE);

    /* With no clock the receiver is left to say when. */
    s_now = 12;
    CHECK(record_ms(1000, true));
    answer(201);
    send_all(s_buf, &s_backoff);
    CHECK(!strstr(s_http.headers, "Timestamp") && status().delivered == 2);
}

static void test_answers(void)
{
    static const struct { answer_t a; muse_notes_send_t send; } cases[] = {
        { { 0, NULL, 0, NULL }, MUSE_NOTES_UNREACHABLE },
        { { -1, NULL, 0, NULL }, MUSE_NOTES_UNREACHABLE },      /* no answer after the note */
        { { 200, "{\"note_id\": \"101112131415161718191a1b1c1d1e1e\"}", 0, NULL }, MUSE_NOTES_UNREACHABLE },
        { { 200, "", 0, NULL }, MUSE_NOTES_UNREACHABLE },
        { { 200, "<html>Sign in</html>", 0, NULL }, MUSE_NOTES_UNREACHABLE },
        { { 200, "{\"note_id\": 5}", 0, NULL }, MUSE_NOTES_UNREACHABLE },
        { { 200, "{\"id\": \"101112131415161718191a1b1c1d1e1f\"}", 0, NULL }, MUSE_NOTES_UNREACHABLE },
        { { 204, NULL, 0, NULL }, MUSE_NOTES_UNREACHABLE },
        { { 302, NULL, 0, NULL }, MUSE_NOTES_UNREACHABLE },
        { { 429, NULL, 0, NULL }, MUSE_NOTES_UNREACHABLE },
        { { 500, NULL, 0, NULL }, MUSE_NOTES_UNREACHABLE },
        { { 200, NULL, 2000, NULL }, MUSE_NOTES_UNREACHABLE },  /* it can't have all of it */
        { { 401, NULL, 0, NULL }, MUSE_NOTES_DENIED },
        { { 403, NULL, 2000, NULL }, MUSE_NOTES_DENIED },       /* said before it had all of it */
        { { 413, NULL, 0, NULL }, MUSE_NOTES_REFUSED },
        { { 422, NULL, 0, NULL }, MUSE_NOTES_REFUSED },
    };
    set_up();
    CHECK(record_ms(3000, true));
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        s_answers[0] = cases[i].a;
        s_answers_n = 1;
        s_requests = 0;
        s_backoff = BACKOFF_MIN_MS;
        TickType_t wait = send_all(s_buf, &s_backoff);
        if (status().send != cases[i].send || status().waiting != 1 || wait != 15000 || !s_http.closed) {
            fprintf(stderr, "case %zu: send %d, %d waiting\n", i, status().send, status().waiting);
            exit(1);
        }
    }
    CHECK(status().delivered == 0);
}

static void test_waits(void)
{
    set_up();
    CHECK(send_all(s_buf, &s_backoff) == portMAX_DELAY && !muse_notes_busy());
    CHECK(record_ms(1000, true));
    /* Doubling, up to ten minutes. */
    static const unsigned waits[] = { 15, 30, 60, 120, 240, 480, 600, 600 };
    for (size_t i = 0; i < 8; i++) {
        s_requests = s_answers_n = 0;
        answer(0);
        CHECK(send_all(s_buf, &s_backoff) == waits[i] * 1000);
    }
    CHECK(muse_notes_busy());
    s_time_us += BUSY_US;
    CHECK(!muse_notes_busy());   /* long enough: Wi-Fi may sleep */
    s_requests = s_answers_n = 0;
    answer(200);
    send_all(s_buf, &s_backoff);
    CHECK(s_backoff == BACKOFF_MIN_MS);

    CHECK(record_ms(1000, true));
    s_wifi = false;
    CHECK(send_all(s_buf, &s_backoff) == portMAX_DELAY && status().send == MUSE_NOTES_NO_WIFI);
    s_wifi = true;
    muse_settings_set_note_url("");
    CHECK(send_all(s_buf, &s_backoff) == portMAX_DELAY && status().send == MUSE_NOTES_NOT_SET);
    CHECK(!muse_notes_busy() && s_requests == 1 && status().waiting == 1);
}

static void test_order(void)
{
    set_up();
    CHECK(record_ms(1000, true) && record_ms(2000, true) && record_ms(3000, true));
    answer(400);
    answer(200);
    answer(200);
    answer(200);
    CHECK(send_all(s_buf, &s_backoff) == 15000);   /* the first is kept, the others went */
    CHECK(s_requests == 3 && status().waiting == 1 && status().waiting_ms == 1000);
    CHECK(status().send == MUSE_NOTES_REFUSED);
    CHECK(send_all(s_buf, &s_backoff) == portMAX_DELAY && strstr(s_http.headers, "Ms: 1000"));
    CHECK(status().waiting == 0 && status().send == MUSE_NOTES_IDLE);
}

static void record_over_it(void)
{
    /* The ring has 16 sectors, and the note going out the first of them. */
    CHECK(record_ms(16000, true) && status().replaced >= 1);
}

static void test_replaced_while_sending(void)
{
    set_up();
    CHECK(record_ms(18000, true));
    CHECK(status().replaces_oldest);   /* a 5 minute note is more than all this flash */
    s_answers[s_answers_n++] = (answer_t){ .status = 200, .meanwhile = record_over_it };
    answer(200);
    CHECK(send_all(s_buf, &s_backoff) == portMAX_DELAY);
    CHECK(s_requests == 2 && status().delivered == 1 && status().waiting == 0);
    CHECK(strstr(s_http.headers, "Ms: 16000") && s_http.got == s_http.declared);
}

static void test_recording(void)
{
    set_up();
    CHECK(record_ms(5000, false) == MUSE_NOTE_NOT_SAVED && status().waiting == 0 && !s_notified);   /* cancelled */
    CHECK(record_ms(0, true));     /* nothing said is still a note, if a short one */
    CHECK(record_ms(60, true) && record_ms(61, true) && status().waiting_ms == 121);

    /* The encoder fails partway, then the flash does: what there is stays. */
    s_opus.fails = true;
    CHECK(record_ms(1000, true) == MUSE_NOTE_SAVED_PART && status().partial == 1);
    s_opus.fails = false;
    s_flash_fails = true;
    CHECK(record_ms(5000, true) == MUSE_NOTE_NOT_SAVED);
    s_flash_fails = false;
    CHECK(record_ms(1000, true) == MUSE_NOTE_SAVED && status().partial == 1);

    /* Too slow for the microphone: some is lost, and counted, and the rest goes on. */
    CHECK(muse_notes_begin());
    static const int16_t second[16000];
    for (int i = 0; i < BACKLOG_SECS + 1; i++) {
        muse_notes_audio(second, 16000);
    }
    CHECK(s_dropped == 16000);
    s_to_come = 0;
    s_will_keep = true;
    CHECK(record_note() == MUSE_NOTE_SAVED_PART && s_rec->samples == BACKLOG_SECS * 16000);
    CHECK(status().partial == 2);

    /* The receiver is told which those are. */
    int whole = 0, partial = 0;
    for (int i = 0; i < 6; i++) {
        s_requests = 0;
        s_answers_n = 1;
        s_answers[0] = (answer_t){ .status = 0 };
        muse_note_info_t n;
        CHECK(next_note(0, &n));
        send_all(s_buf, &s_backoff);
        CHECK(!strstr(s_http.headers, "X-Note-Partial: 1\n") == !n.partial);
        *(n.partial ? &partial : &whole) += 1;
        CHECK(delete_note(n.seq));
    }
    CHECK(whole == 4 && partial == 2 && status().waiting == 0 && status().partial == 0);
}

/* With the storage full, cancelling costs nothing and keeping costs the oldest. */
static void test_full(void)
{
    set_up();
    CHECK(record_ms(7000, true) && record_ms(7000, true) && record_ms(7000, true));
    CHECK(status().replaces_oldest);
    for (int i = 0; i < 3; i++) {
        CHECK(record_ms(9000, false) == MUSE_NOTE_NOT_SAVED);
        CHECK(status().waiting == 3 && status().replaced == 0);
    }
    mount();
    CHECK(status().waiting == 3);
    CHECK(record_ms(9000, true) == MUSE_NOTE_SAVED);
    CHECK(status().waiting == 3 && status().replaced == 1 && status().waiting_ms == 23000);
}

/* The receiver has the note, but the flash won't delete it. */
static void test_stuck(void)
{
    set_up();
    CHECK(record_ms(1000, true) && record_ms(2000, true));
    answer(200);
    answer(0);
    s_flash_stuck = true;
    CHECK(send_all(s_buf, &s_backoff) == 15000 && s_requests == 2);   /* the other one still gets its try */
    CHECK(status().delivered == 0 && status().waiting == 2);
    s_answers_n = s_requests = 0;
    answer(200);
    CHECK(send_all(s_buf, &s_backoff) == 15000 && s_requests == 1);   /* not sent a second time */
    CHECK(strstr(s_http.headers, "Ms: 2000") && status().delivered == 0 && status().send == MUSE_NOTES_STUCK);
    s_flash_stuck = false;
    s_wifi = false;   /* deleting needs none */
    CHECK(send_all(s_buf, &s_backoff) == portMAX_DELAY && s_requests == 1);
    CHECK(status().delivered == 2 && status().waiting == 0 && status().send == MUSE_NOTES_IDLE);
    mount();
    CHECK(status().waiting == 0);
}

static void test_home_only(void)
{
    static const struct { const char *address; bool home; } cases[] = {
        { "10.1.2.3", true }, { "172.16.0.9", true }, { "172.31.255.1", true }, { "192.168.0.7", true },
        { "169.254.3.4", true }, { "fe80::1", true }, { "fd12:3456::1", true },
        { NULL, false }, { "8.8.8.8", false }, { "172.15.0.1", false }, { "172.32.0.1", false }, { "192.169.0.1", false },
        { "100.64.0.1", false }, { "0.0.0.0", false }, { "2001:db8::1", false }, { "::ffff:8.8.8.8", false },
    };
    set_up();
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        s_address = cases[i].address;
        CHECK(record_ms(1000, true));
        s_answers_n = s_requests = 0;
        answer(200);
        send_all(s_buf, &s_backoff);
        if (s_requests != cases[i].home || status().waiting != !cases[i].home) {
            fprintf(stderr, "case %zu\n", i);
            exit(1);
        }
        muse_note_info_t n;
        if (!cases[i].home) {
            CHECK(status().send == MUSE_NOTES_UNREACHABLE && next_note(0, &n) && delete_note(n.seq));
        }
    }
}

/* Against the real receiver: test_muse_notes.py passes the requests on, and has its own checks. */
static void test_wire(void)
{
    s_wire = true;
    set_up();
    s_now = 1798803960;
    CHECK(record_ms(7300, true));
    send_all(s_buf, &s_backoff);
    CHECK(status().delivered == 1 && status().waiting == 0);
    /* Stored, but the answer gets lost: it comes again. */
    CHECK(record_ms(2000, true));
    send_all(s_buf, &s_backoff);
    CHECK(status().waiting == 1 && status().send == MUSE_NOTES_UNREACHABLE);
    send_all(s_buf, &s_backoff);
    CHECK(status().delivered == 2 && status().waiting == 0);
    /* Without a clock, and with a piece missing. */
    s_now = 12;
    s_opus.fails = true;
    CHECK(record_ms(1000, true) == MUSE_NOTE_SAVED_PART);
    s_opus.fails = false;
    send_all(s_buf, &s_backoff);
    CHECK(status().delivered == 3);
    /* The token has changed on the other side. */
    CHECK(record_ms(1000, true));
    send_all(s_buf, &s_backoff);
    CHECK(status().waiting == 1 && status().send == MUSE_NOTES_DENIED && s_requests == 5);
}

static void test_no_room(void)
{
    s_in_table = false;
    s_no_room = true;
    set_up();
    CHECK(s_registered == 1 && !status().storage && !muse_notes_begin());
    CHECK(send_all(s_buf, &s_backoff) == portMAX_DELAY && !s_requests);
}

static void test_start(void)
{
    /* A device whose partition table is from before, with Wi-Fi later than this. */
    s_in_table = false;
    set_up();
    CHECK(s_registered == 1);
    CHECK(record_ms(1000, true));
    s_wifi = false;
    s_loop_missing = 2;
    s_notified = 0;
    if (!setjmp(s_waits)) {
        sender_task(s_buf);
    }
    CHECK(s_wait == portMAX_DELAY && !s_clock_started && !s_requests && !muse_notes_sending());
    CHECK(status().waiting == 1);   /* found again */
    s_wifi = true;
    s_on_ip(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, NULL);
    answer(200);
    if (!setjmp(s_waits)) {
        sender_task(s_buf);
    }
    CHECK(s_clock_started == 1 && status().waiting == 0);
}

static bool receiver_is(const char *want_url, const char *want_token, const char *want_cert)
{
    char url[MUSE_NOTE_URL_MAX + 1], token[MUSE_NOTE_TOKEN_MAX + 1], cert[MUSE_NOTE_CERT_MAX + 1];
    muse_settings_note_receiver(url, token, cert);
    return !strcmp(url, want_url) && !strcmp(token, want_token) && !strcmp(cert, want_cert);
}

static void test_settings(void)
{
    char big[MUSE_NOTE_CERT_MAX + 2];
    CHECK(muse_settings_init() == ESP_OK);
    CHECK(muse_settings_dictaphone() && !muse_settings_notes_set_up());
    CHECK(muse_settings_set_note_url("http://mac.local/notes") == ESP_ERR_INVALID_ARG);
    CHECK(muse_settings_set_note_url(URL) == ESP_ERR_INVALID_STATE);
    CHECK(muse_settings_set_note_token(TOKEN) == ESP_OK);
    CHECK(muse_settings_set_note_url(URL) == ESP_ERR_INVALID_STATE);
    CHECK(muse_settings_set_note_cert("abc", false) == ESP_OK && muse_settings_set_note_cert("def", true) == ESP_OK);
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    CHECK(muse_settings_set_note_cert(big, false) == ESP_ERR_INVALID_SIZE);
    CHECK(muse_settings_set_note_cert(big + 1, true) == ESP_ERR_INVALID_SIZE);
    CHECK(muse_settings_set_note_token(big) == ESP_ERR_INVALID_SIZE);
    CHECK(muse_settings_set_note_url(big) == ESP_ERR_INVALID_SIZE);
    CHECK(!muse_settings_notes_set_up());
    CHECK(muse_settings_set_note_url(URL) == ESP_OK && muse_settings_notes_set_up());
    muse_settings_set_dictaphone(false);

    CHECK(muse_settings_init() == ESP_OK);   /* as after a restart */
    CHECK(!muse_settings_dictaphone() && muse_settings_notes_set_up());
    CHECK(receiver_is(URL, TOKEN, "abcdef"));

    /* A new receiver comes into use all at once, or not at all. */
    CHECK(muse_settings_set_note_cert("ghi", false) == ESP_OK && muse_settings_set_note_token("other") == ESP_OK);
    CHECK(receiver_is(URL, TOKEN, "abcdef"));
    s_nvs_error = ESP_FAIL;
    CHECK(muse_settings_set_note_url(URL "/2") == ESP_FAIL && receiver_is(URL, TOKEN, "abcdef"));
    CHECK(muse_settings_set_note_url("") == ESP_FAIL && receiver_is(URL, TOKEN, "abcdef"));
    s_nvs_error = ESP_OK;
    CHECK(muse_settings_init() == ESP_OK && receiver_is(URL, TOKEN, "abcdef"));
    CHECK(muse_settings_set_note_url(URL "/2") == ESP_OK && receiver_is(URL "/2", TOKEN, "abcdef"));
    CHECK(muse_settings_set_note_token("other") == ESP_OK && muse_settings_set_note_cert("ghi", false) == ESP_OK);
    CHECK(muse_settings_set_note_url(URL) == ESP_OK && receiver_is(URL, "other", "ghi"));
    CHECK(muse_settings_init() == ESP_OK && receiver_is(URL, "other", "ghi"));

    CHECK(muse_settings_set_note_url("") == ESP_OK && receiver_is("", "", ""));
    CHECK(muse_settings_init() == ESP_OK && !muse_settings_notes_set_up() && receiver_is("", "", ""));
    CHECK(muse_settings_set_note_url(URL) == ESP_ERR_INVALID_STATE);
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*run)(void); } tests[] = {
        { "note", test_note },
        { "answers", test_answers },
        { "waits", test_waits },
        { "order", test_order },
        { "replaced", test_replaced_while_sending },
        { "recording", test_recording },
        { "start", test_start },
        { "full", test_full },
        { "stuck", test_stuck },
        { "home_only", test_home_only },
        { "wire", test_wire },
        { "no_room", test_no_room },
        { "settings", test_settings },
    };
    for (size_t i = 0; argc > 1 && i < sizeof(tests) / sizeof(tests[0]); i++) {
        if (!strcmp(argv[1], tests[i].name)) {
            tests[i].run();
            return 0;
        }
    }
    return 2;
}
