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

#include "muse_notes.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "lwip/netdb.h"
#include "mbedtls/base64.h"
#include "opus.h"

#include "muse_audio.h"
#include "muse_mem.h"
#include "muse_note_store.h"
#include "muse_ogg.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_wifi.h"

/*
 * Two tasks. The recorder takes the voice task's audio through a buffer, so
 * that neither the encoder nor an erase can hold up the microphone, and writes
 * it to flash as Opus. The sender calls the receiver (DICTAPHONE.md).
 */

static const char *TAG = "muse_notes";

/* As in partitions_muse.csv: a device updated over the air keeps its old table. */
#define PARTITION_SUBTYPE 0x42
#define PARTITION_LABEL "notes"
#define PARTITION_AT 0x830000
#define PARTITION_SIZE (4 * 1024 * 1024)

#define BITRATE 16000
#define FRAME (MUSE_AUDIO_RATE * 60 / 1000)
#define OGG_SAMPLES(n) ((n) * (48000 / MUSE_AUDIO_RATE))
#define BACKLOG_SECS 4                      /* audio waiting for the encoder and the flash */
#define FULL_NOTE_BYTES (MUSE_NOTE_MAX_SECS * (BITRATE / 8 + 100))   /* with Ogg's share */

#define TIMEOUT_MS 10000
#define BACKOFF_MIN_MS 15000
#define BACKOFF_MAX_MS (10 * 60 * 1000)
#define BUSY_US (30LL * 60 * 1000000)       /* stay on Wi-Fi this long for a note that can't go */
#define CHUNK 4096
#define ANSWER_MAX 512
#define CLOCK_SET 1767225600                /* 2026: a clock before this hasn't been set */

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static muse_notes_status_t s_status;        /* under s_mux, so the screen never waits for the flash */
static int64_t s_newest_us;                 /* when the last note was recorded, or the device started */
static volatile bool s_sending;

static SemaphoreHandle_t s_store;           /* around every muse_note_store_* call */
static TaskHandle_t s_recorder, s_sender;

static StreamBufferHandle_t s_pcm;
static SemaphoreHandle_t s_done;            /* the recorder has finished with a note */
static uint8_t s_id[MUSE_NOTE_ID_BYTES];
static int64_t s_recorded_at;
static volatile bool s_stop, s_keep, s_whole;
static volatile muse_notes_saved_t s_saved;
static size_t s_dropped;                    /* samples the recorder was too slow for */
static volatile bool s_unsaved;             /* from muse_notes_begin() until muse_notes_end() is done */
static volatile int64_t s_began_us;

static struct {
    OpusEncoder *opus;
    opus_int32 lookahead;
    int16_t pcm[FRAME];
    uint32_t samples;                       /* recorded */
    uint32_t encoded;                       /* and padding */
    int64_t encode_us, store_us;
    muse_ogg_t ogg;
} *s_rec;

/* ---- The flash ---- */

static bool flash_read(void *ctx, uint32_t at, void *buf, size_t len)
{
    return esp_partition_read(ctx, at, buf, len) == ESP_OK;
}

static bool flash_write(void *ctx, uint32_t at, const void *buf, size_t len)
{
    return esp_partition_write(ctx, at, buf, len) == ESP_OK;
}

static bool flash_erase(void *ctx, uint32_t at)
{
    return esp_partition_erase_range(ctx, at, MUSE_NOTE_SECTOR) == ESP_OK;
}

static void lock(void)
{
    xSemaphoreTake(s_store, portMAX_DELAY);
}

/* Tells the screen what the store holds now. */
static void unlock(void)
{
    muse_note_stats_t st;
    muse_note_store_stats(&st);
    portENTER_CRITICAL(&s_mux);
    s_status.waiting = st.notes;
    s_status.waiting_ms = st.ms;
    s_status.partial = st.partial;
    s_status.used_pct = st.size ? (int)((uint64_t)st.used * 100 / st.size) : 0;
    s_status.replaces_oldest = st.notes && st.ahead < FULL_NOTE_BYTES;
    s_status.replaced = st.replaced;
    portEXIT_CRITICAL(&s_mux);
    xSemaphoreGive(s_store);
}

static void mount(void)
{
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, PARTITION_SUBTYPE, PARTITION_LABEL);
    if (!part) {
        esp_err_t err = esp_partition_register_external(NULL, PARTITION_AT, PARTITION_SIZE, PARTITION_LABEL,
                                                        ESP_PARTITION_TYPE_DATA, PARTITION_SUBTYPE, &part);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "no room in flash for notes (%s)", esp_err_to_name(err));
            return;
        }
        /* IDF has checked that it's on the chip and overlaps nothing in the table. */
        ESP_LOGI(TAG, "not in the partition table: using 4 MB at 0x%x", PARTITION_AT);
    }
    muse_note_flash_t flash = {
        .size = part->size,
        .ctx = (void *)part,
        .read = flash_read,
        .write = flash_write,
        .erase = flash_erase,
    };
    lock();
    bool ok = muse_note_store_mount(&flash);
    unlock();
    muse_notes_status_t st;
    muse_notes_status(&st);
    ESP_LOGI(TAG, "%s: %d notes, %u s, %d%% full", ok ? "ready" : "can't read the notes", st.waiting,
             (unsigned)(st.waiting_ms / 1000), st.used_pct);
    portENTER_CRITICAL(&s_mux);
    s_status.storage = ok;
    portEXIT_CRITICAL(&s_mux);
}

/* ---- Recording ---- */

static bool store_page(void *ctx, const void *data, size_t len)
{
    (void)ctx;
    int64_t t0 = esp_timer_get_time();
    lock();
    bool ok = muse_note_store_append(data, len, s_rec->samples / (MUSE_AUDIO_RATE / 1000));
    unlock();
    s_rec->store_us += esp_timer_get_time() - t0;
    return ok;
}

static bool encode_frame(void)
{
    uint8_t packet[MUSE_OGG_PACKET_MAX];
    int64_t t0 = esp_timer_get_time();
    int n = opus_encode(s_rec->opus, s_rec->pcm, FRAME, packet, sizeof(packet));
    s_rec->encode_us += esp_timer_get_time() - t0;
    if (n < 0) {
        ESP_LOGE(TAG, "encoder: %s", opus_strerror(n));
        return false;
    }
    s_rec->encoded += FRAME;
    return muse_ogg_packet(&s_rec->ogg, packet, (size_t)n, OGG_SAMPLES(FRAME));
}

/* Records until muse_notes_end(). */
static muse_notes_saved_t record_note(void)
{
    opus_encoder_ctl(s_rec->opus, OPUS_RESET_STATE);
    s_rec->samples = s_rec->encoded = 0;
    s_rec->encode_us = s_rec->store_us = 0;
    uint32_t serial;
    memcpy(&serial, s_id, sizeof(serial));
    lock();
    bool ok = muse_note_store_begin(s_id, s_recorded_at);
    unlock();
    ok = ok && muse_ogg_begin(&s_rec->ogg, serial, MUSE_AUDIO_RATE, (uint16_t)OGG_SAMPLES(s_rec->lookahead),
                              store_page, NULL);

    size_t have = 0;   /* bytes of the frame */
    for (;;) {
        bool stop = s_stop;   /* before the read: nothing comes after it, so an empty read is the end */
        size_t got = xStreamBufferReceive(s_pcm, (uint8_t *)s_rec->pcm + have, sizeof(s_rec->pcm) - have,
                                          stop ? 0 : pdMS_TO_TICKS(50));
        have += got;
        if (have == sizeof(s_rec->pcm)) {
            s_rec->samples += FRAME;
            ok = ok && (!stop || s_keep) && encode_frame();
            have = 0;
        } else if (stop && !got) {
            break;
        }
    }
    if (!s_keep) {
        lock();
        muse_note_store_cancel();
        unlock();
        ESP_LOGI(TAG, "note dropped");
        return MUSE_NOTE_NOT_SAVED;
    }
    /* The rest, and silence until the encoder has let go of all of it. */
    s_rec->samples += have / sizeof(int16_t);
    while (ok && s_rec->encoded < s_rec->samples + s_rec->lookahead) {
        memset((uint8_t *)s_rec->pcm + have, 0, sizeof(s_rec->pcm) - have);
        ok = encode_frame();
        have = 0;
    }
    ok = ok && muse_ogg_end(&s_rec->ogg, OGG_SAMPLES((uint64_t)s_rec->samples));
    muse_note_info_t kept;
    lock();
    bool any = muse_note_store_finish(ok && s_whole && !s_dropped, &kept);
    unlock();
    muse_notes_saved_t saved = !any ? MUSE_NOTE_NOT_SAVED : kept.partial ? MUSE_NOTE_SAVED_PART : MUSE_NOTE_SAVED;
    unsigned ms = s_rec->samples / (MUSE_AUDIO_RATE / 1000);
    ESP_LOGI(TAG, "note %s: %u.%u s, encoder %u%% of a core, flash %u ms, %u samples lost, %u bytes of stack left",
             saved == MUSE_NOTE_SAVED ? "saved" : any ? "SAVED IN PART" : "NOT SAVED", ms / 1000, ms / 100 % 10,
             (unsigned)(s_rec->encode_us / 10 / (ms ? ms : 1)), (unsigned)(s_rec->store_us / 1000),
             (unsigned)s_dropped, (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return saved;
}

static void recorder_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        s_saved = record_note();
        xSemaphoreGive(s_done);
    }
}

bool muse_notes_begin(void)
{
    muse_notes_status_t st;
    muse_notes_status(&st);
    if (!st.storage) {
        return false;
    }
    esp_fill_random(s_id, sizeof(s_id));
    time_t now = time(NULL);
    s_recorded_at = now > CLOCK_SET ? now : 0;
    s_dropped = 0;
    s_stop = s_keep = false;
    s_began_us = esp_timer_get_time();
    s_unsaved = true;
    xTaskNotifyGive(s_recorder);
    return true;
}

void muse_notes_audio(const int16_t *pcm, size_t frames)
{
    size_t len = frames * sizeof(*pcm);
    if (xStreamBufferSpacesAvailable(s_pcm) < len) {
        s_dropped += frames;
        return;
    }
    xStreamBufferSend(s_pcm, pcm, len, 0);
}

muse_notes_saved_t muse_notes_end(bool keep, bool whole)
{
    s_whole = whole;
    s_keep = keep;
    s_stop = true;
    xSemaphoreTake(s_done, portMAX_DELAY);
    s_unsaved = false;   /* in flash, or dropped on purpose */
    if (keep) {
        portENTER_CRITICAL(&s_mux);
        s_newest_us = esp_timer_get_time();
        portEXIT_CRITICAL(&s_mux);
        muse_notes_retry();
    }
    return s_saved;
}

/* ---- Sending ---- */

static void set_send(muse_notes_send_t send, int pct)
{
    portENTER_CRITICAL(&s_mux);
    s_status.send = send;
    s_status.send_pct = pct;
    portEXIT_CRITICAL(&s_mux);
}

static bool next_note(uint32_t after, muse_note_info_t *out)
{
    lock();
    bool found = muse_note_store_next(after, out);
    unlock();
    return found;
}

static void id_text(const muse_note_info_t *n, char out[2 * MUSE_NOTE_ID_BYTES + 1])
{
    for (int i = 0; i < MUSE_NOTE_ID_BYTES; i++) {
        snprintf(out + 2 * i, 3, "%02x", n->id[i]);
    }
}

static void set_headers(esp_http_client_handle_t c, const muse_note_info_t *n, const char *id, const char *token)
{
    char v[8 + MUSE_NOTE_TOKEN_MAX + 1];   /* the client keeps copies */
    snprintf(v, sizeof(v), "Bearer %s", token);
    esp_http_client_set_header(c, "Authorization", v);
    esp_http_client_set_header(c, "Content-Type", "audio/ogg");
    esp_http_client_set_header(c, "X-Note-Id", id);
    snprintf(v, sizeof(v), "%u", (unsigned)n->ms);
    esp_http_client_set_header(c, "X-Note-Duration-Ms", v);
    if (n->recorded_at) {
        snprintf(v, sizeof(v), "%lld", (long long)n->recorded_at);
        esp_http_client_set_header(c, "X-Note-Timestamp", v);
    }
    if (n->partial) {
        esp_http_client_set_header(c, "X-Note-Partial", "1");
    }
}

typedef enum {
    BODY_SENT,
    BODY_CUT,      /* the connection went away */
    BODY_GONE,     /* the note did: a newer one took its place, or the flash failed */
} body_t;

static body_t send_body(esp_http_client_handle_t c, const muse_note_info_t *n, char *buf)
{
    for (uint32_t at = 0; at < n->bytes;) {
        set_send(MUSE_NOTES_SENDING, (int)((uint64_t)at * 100 / n->bytes));
        lock();
        size_t len = muse_note_store_read(n->seq, at, buf, CHUNK);
        unlock();
        if (!len) {
            return BODY_GONE;
        }
        for (size_t sent = 0; sent < len;) {
            int w = esp_http_client_write(c, buf + sent, (int)(len - sent));
            if (w <= 0) {
                return BODY_CUT;
            }
            sent += (size_t)w;
        }
        at += len;
    }
    set_send(MUSE_NOTES_SENDING, 100);
    return BODY_SENT;
}

/* What the receiver's answer means: MUSE_NOTES_IDLE if it has the note. */
static muse_notes_send_t judge(int status, const char *answer, int len, const char *id)
{
    switch (status) {
    case 200:
    case 201: {
        cJSON *root = len > 0 ? cJSON_ParseWithLength(answer, (size_t)len) : NULL;
        const cJSON *got = cJSON_GetObjectItem(root, "note_id");
        bool ours = cJSON_IsString(got) && !strcmp(got->valuestring, id);
        cJSON_Delete(root);
        return ours ? MUSE_NOTES_IDLE : MUSE_NOTES_UNREACHABLE;
    }
    case 401:
    case 403:
        return MUSE_NOTES_DENIED;
    case 400:
    case 404:
    case 405:
    case 409:
    case 410:
    case 411:
    case 413:
    case 415:
    case 422:
        return MUSE_NOTES_REFUSED;
    default:
        return MUSE_NOTES_UNREACHABLE;
    }
}

static bool private_address(const struct sockaddr *a)
{
    if (a->sa_family == AF_INET) {
        uint32_t ip = ntohl(((const struct sockaddr_in *)a)->sin_addr.s_addr);
        return ip >> 24 == 10 || ip >> 20 == 0xac1 || ip >> 16 == 0xc0a8 || ip >> 16 == 0xa9fe;
    }
    if (a->sa_family == AF_INET6) {
        const uint8_t *ip = (const uint8_t *)&((const struct sockaddr_in6 *)a)->sin6_addr;
        return (ip[0] & 0xfe) == 0xfc || (ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80);
    }
    return false;
}

/* Notes stay on the home network: not even the right certificate is called at a public address. */
static bool at_home(const char *url)
{
    char host[MUSE_NOTE_URL_MAX + 1];
    const char *from = url + strlen("https://");
    bool v6 = from[0] == '[';
    from += v6;
    size_t len = strcspn(from, v6 ? "]" : ":/?#");
    memcpy(host, from, len);
    host[len] = '\0';
    struct addrinfo hints = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM }, *found = NULL;
    if (getaddrinfo(host, NULL, &hints, &found) != 0 || !found) {
        ESP_LOGW(TAG, "%s not found on this network", host);
        return false;
    }
    bool ok = true;
    for (const struct addrinfo *a = found; a; a = a->ai_next) {
        ok = ok && private_address(a->ai_addr);
    }
    freeaddrinfo(found);
    if (!ok) {
        ESP_LOGE(TAG, "%s isn't an address on a home network: nothing is sent there", host);
    }
    return ok;
}

/* One request with a note in it. Returns MUSE_NOTES_IDLE once the receiver has the note. */
static muse_notes_send_t post_note(const muse_note_info_t *n, char *buf)
{
    char url[MUSE_NOTE_URL_MAX + 1], token[MUSE_NOTE_TOKEN_MAX + 1], id[2 * MUSE_NOTE_ID_BYTES + 1];
    unsigned char der[MUSE_NOTE_CERT_MAX * 3 / 4 + 1];
    size_t der_len = 0;
    muse_settings_note_receiver(url, token, buf);
    if (mbedtls_base64_decode(der, sizeof(der), &der_len, (const unsigned char *)buf, strlen(buf)) != 0) {
        ESP_LOGW(TAG, "the receiver's certificate isn't base64");
        return MUSE_NOTES_UNREACHABLE;
    }
    if (!at_home(url)) {
        return MUSE_NOTES_UNREACHABLE;
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = TIMEOUT_MS,
        .buffer_size_tx = 1024,
        /* This certificate and no other, whatever address it's at. */
        .cert_pem = (const char *)der,
        .cert_len = der_len,
        .skip_cert_common_name_check = true,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return MUSE_NOTES_UNREACHABLE;
    }
    id_text(n, id);
    set_headers(c, n, id, token);
    muse_notes_send_t result = MUSE_NOTES_UNREACHABLE;
    int status = 0;
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = esp_http_client_open(c, (int)n->bytes);
    if (err == ESP_OK) {
        body_t body = send_body(c, n, buf);
        if (body == BODY_GONE) {
            result = MUSE_NOTES_REFUSED;
        } else if (esp_http_client_fetch_headers(c) >= 0) {   /* cut off too: it may have said why */
            status = esp_http_client_get_status_code(c);
            int len = esp_http_client_read_response(c, buf, ANSWER_MAX);
            result = judge(status, buf, len, id);
            if (body != BODY_SENT && result == MUSE_NOTES_IDLE) {
                result = MUSE_NOTES_UNREACHABLE;   /* it can't have all of it */
            }
        }
    }
    esp_http_client_cleanup(c);
    ESP_LOGI(TAG, "note %.8s, %u bytes: %s (%s, HTTP %d) after %u ms", id, (unsigned)n->bytes,
             result == MUSE_NOTES_IDLE ? "delivered" : "not delivered", esp_err_to_name(err), status,
             (unsigned)((esp_timer_get_time() - t0) / 1000));
    return result;
}

static bool still_there(uint32_t seq)
{
    muse_note_info_t n;
    return next_note(seq - 1, &n) && n.seq == seq;
}

/* False: the flash won't let go of the note. */
static bool delete_note(uint32_t seq)
{
    lock();
    bool gone = muse_note_store_delete(seq);
    unlock();
    return gone || !still_there(seq);   /* or a newer note took its place meanwhile */
}

/* Gives every note one try, oldest first. Returns how long to wait before the next. */
static TickType_t send_all(char *buf, uint32_t *backoff_ms)
{
    muse_note_info_t n;
    uint32_t after = 0;
    muse_notes_send_t state = MUSE_NOTES_IDLE;
    while (next_note(after, &n)) {
        /* One that had only to be deleted isn't sent a second time. */
        bool send = n.state == MUSE_NOTE_KEPT;
        if (send && (!muse_settings_notes_set_up() || !muse_wifi_connected())) {
            set_send(muse_settings_notes_set_up() ? MUSE_NOTES_NO_WIFI : MUSE_NOTES_NOT_SET, 0);
            return portMAX_DELAY;   /* muse_notes_retry() says when that changes */
        }
        muse_notes_send_t r = send ? post_note(&n, buf) : MUSE_NOTES_IDLE;
        if (r == MUSE_NOTES_IDLE) {
            if (send) {
                *backoff_ms = BACKOFF_MIN_MS;
            }
            if (delete_note(n.seq)) {
                portENTER_CRITICAL(&s_mux);
                s_status.delivered += n.state != MUSE_NOTE_CANCELLED;
                portEXIT_CRITICAL(&s_mux);
            } else {
                ESP_LOGE(TAG, "the flash won't delete note %u", (unsigned)n.seq);
                state = MUSE_NOTES_STUCK;
            }
            after = n.seq;
        } else if (r == MUSE_NOTES_REFUSED) {
            /* On to the next. There's nothing to say of one that is gone. */
            if (still_there(n.seq)) {
                state = r;
            }
            after = n.seq;
        } else {
            state = r;
            break;
        }
    }
    set_send(state, 0);
    if (state == MUSE_NOTES_IDLE) {
        return portMAX_DELAY;
    }
    uint32_t wait = *backoff_ms;
    *backoff_ms = wait * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : wait * 2;
    return pdMS_TO_TICKS(wait);
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    (void)arg;
    (void)base;
    (void)event;
    (void)data;
    muse_notes_retry();
}

static void sender_task(void *arg)
{
    char *buf = arg;
    bool sntp_on = false;
    uint32_t backoff_ms = BACKOFF_MIN_MS;
    mount();
    /* The event loop may not be there yet this early. */
    while (esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_got_ip, NULL) == ESP_ERR_INVALID_STATE) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    for (;;) {
        if (!sntp_on && muse_wifi_connected()) {
            /* For when a note was recorded; nothing else here needs the time. */
            esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            sntp_on = esp_netif_sntp_init(&sntp) == ESP_OK;
        }
        s_sending = true;
        muse_state_nudge();   /* the voice task keeps Wi-Fi at full power meanwhile */
        TickType_t wait = send_all(buf, &backoff_ms);
        s_sending = false;
        if (ulTaskNotifyTake(pdTRUE, wait)) {
            backoff_ms = BACKOFF_MIN_MS;
        }
    }
}

void muse_notes_retry(void)
{
    if (s_sender) {
        xTaskNotifyGive(s_sender);
    }
}

/* ---- */

void muse_notes_status(muse_notes_status_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_status;
    portEXIT_CRITICAL(&s_mux);
}

bool muse_notes_unsaved(void)
{
    return s_unsaved;
}

bool muse_notes_saving(void)
{
    return s_unsaved && s_stop;
}

void muse_notes_last_start(int64_t *began_us, size_t *dropped)
{
    *began_us = s_began_us;
    *dropped = s_dropped;
}

bool muse_notes_sending(void)
{
    return s_sending;
}

bool muse_notes_busy(void)
{
    portENTER_CRITICAL(&s_mux);
    bool recent = s_status.waiting && s_status.send != MUSE_NOTES_NOT_SET
                  && esp_timer_get_time() - s_newest_us < BUSY_US;
    portEXIT_CRITICAL(&s_mux);
    return s_sending || recent;
}

static bool make_encoder(void)
{
    s_rec = heap_caps_calloc(1, sizeof(*s_rec), MUSE_BIG_CAPS);
    int err = OPUS_ALLOC_FAIL;
    if (s_rec) {
        s_rec->opus = opus_encoder_create(MUSE_AUDIO_RATE, 1, OPUS_APPLICATION_VOIP, &err);
    }
    if (err != OPUS_OK) {
        return false;
    }
    opus_encoder_ctl(s_rec->opus, OPUS_SET_BITRATE(BITRATE));
    opus_encoder_ctl(s_rec->opus, OPUS_SET_COMPLEXITY(0));   /* a fifth of a core; more is hardly better */
    opus_encoder_ctl(s_rec->opus, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    opus_encoder_ctl(s_rec->opus, OPUS_GET_LOOKAHEAD(&s_rec->lookahead));
    return true;
}

esp_err_t muse_notes_start(void)
{
    s_store = xSemaphoreCreateMutex();
    s_done = xSemaphoreCreateBinary();
    s_pcm = xStreamBufferCreateWithCaps(BACKLOG_SECS * MUSE_AUDIO_RATE * sizeof(int16_t), FRAME * sizeof(int16_t),
                                        MUSE_BIG_CAPS);
    char *buf = heap_caps_malloc(CHUNK, MUSE_BIG_CAPS);
    if (!s_store || !s_done || !s_pcm || !buf || !make_encoder()) {
        return ESP_ERR_NO_MEM;
    }
    /* Off the audio core, and the encoder ahead of the sender. Both write flash. */
    if (xTaskCreatePinnedToCoreWithCaps(recorder_task, "note_rec", 16 * 1024, NULL, 4, &s_recorder,
                                        !MUSE_AUDIO_CORE, MUSE_FLASH_STACK_CAPS) != pdPASS
        || xTaskCreatePinnedToCoreWithCaps(sender_task, "note_send", 12 * 1024, buf, 3, &s_sender,
                                           !MUSE_AUDIO_CORE, MUSE_FLASH_STACK_CAPS) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
