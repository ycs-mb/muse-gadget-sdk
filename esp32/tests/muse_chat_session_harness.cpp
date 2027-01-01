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

/* Runs voice notes through muse_chat_session.cpp for test_muse_chat_session.py,
 * standing in for the VM. The argument says what becomes of the note; prints
 * whether all of it went up, whether muse_hatch_turn_uploaded() says so, and the
 * last event. With "reply", the other arguments are steps of a conversation:
 * see reply_step(). */
#include "../components/muse/muse_chat_session.cpp"

#include <string>
#include <thread>

static ClientSession *s_vm_end;
static bool s_speaker_on = true;

/* What the session task does between commands. */
static void step(void)
{
    cmd_t cmd;
    while (xQueueReceive(s_cmds, &cmd, 0) == pdTRUE) {
        handle(cmd);
    }
    if (s_turn.phase == P_LISTEN && !record_note()) {
        drop_connection("send failed");
    }
}

/* Records `secs` of speech as the voice task does, up to but not including the release. */
static void speak(int secs)
{
    static int16_t pcm[MIC_RATE / 50];
    muse_hatch_turn_begin();
    for (int i = 0; i < secs * 50; i++) {
        muse_hatch_turn_audio(pcm, MIC_RATE / 50);
        step();
    }
}

static void answer(ServiceFrameKind kind, int status)
{
    DecodedServiceFrame f;
    f.stream_id = s_turn.chat_id;
    f.kind = kind;
    f.response.status = status;
    f.response.end_body = true;
    if (!on_frame(f)) {
        drop_connection("receive failed");
    }
}

static const char *last_event(void)
{
    static const char *const names[] = { "none", "heard", "reply", "done", "error", "sent" };
    char text[EV_TEXT];
    muse_hatch_ev_t ev, last = MUSE_HATCH_EV_NONE;
    while ((ev = muse_hatch_turn_event(text, sizeof(text))) != MUSE_HATCH_EV_NONE) {
        last = ev;
    }
    return names[last];
}

/* An event from the VM about the reply's message `id`, as its line of JSON would be read. */
static void event(const char *name, std::string id, const char *key, std::string text)
{
    cJSON content = { .valuestring = text.data(), .string = (char *)key };
    cJSON message = { .next = &content, .valuestring = id.data(), .string = (char *)"message_id" };
    cJSON payload = { .child = &message, .string = (char *)"payload" };
    cJSON what = { .next = &payload, .valuestring = (char *)name, .string = (char *)"event" };
    cJSON type = { .next = &what, .valuestring = (char *)"event", .string = (char *)"type" };
    cJSON line = { .child = &type };
    on_event(&line);
}

/* Prints the reply's text if there's been more since the last read. */
static void read_reply(size_t cap)
{
    static uint32_t version;
    std::string out(cap + 64, '\x7f');
    int len = muse_hatch_turn_text(out.data(), cap, &version);
    if (len <= 0) {
        printf(len ? "no change" : "none yet");
    } else if (out.find_first_not_of('\x7f', cap) != std::string::npos || !memchr(out.data(), '\0', cap)) {
        printf("overrun");
    } else if (strlen(out.c_str()) != (size_t)len) {
        printf("wrong length");
    } else {
        printf("%s", out.c_str());
    }
    putchar('\0');
}

/* Corrects a message over and over while another task reads the reply and its
 * caption: each read must give one of the two texts, whole. */
static void race(void)
{
    static const std::string TEXTS[] = { std::string(3000, 'a'), std::string(2000, 'b') };
    std::atomic<bool> stop{false};
    std::atomic<int> reads{0}, bad{0};
    add_text(s_turn.msgs[bind_msg("a", nullptr)], TEXTS[0].c_str());
    std::thread reader([&] {
        uint32_t version = 0;
        std::string out(MUSE_HATCH_TURN_TEXT_MAX, '\0');
        char page[200];
        while (!stop) {
            if (muse_hatch_turn_text(out.data(), out.size(), &version) >= 0) {
                reads++;
                bad += out.c_str() != TEXTS[0] && out.c_str() != TEXTS[1];
            }
            bad += !muse_hatch_turn_caption(0, page, sizeof(page));
        }
    });
    for (int i = 1; i < 20000 || reads < 100; i++) {
        s_turn.msgs[0].done = false;
        message_done(0, TEXTS[i % 2].c_str());
    }
    stop = true;
    reader.join();
    printf(bad ? "%d of %d reads were wrong" : "ok", bad.load(), reads.load());
    putchar('\0');
}

/* One step: "speaker:on|off"; "ask", a new voice note, up and acked; an event,
 * "start|text|done|assistant:<message id>:<text>"; "speak", which prints how many
 * speech requests are open; "read:<cap>"; "race". What's printed ends in a NUL. */
static void reply_step(const std::string &arg)
{
    size_t colon = arg.find(':');
    std::string op = arg.substr(0, colon);
    std::string rest = colon == std::string::npos ? "" : arg.substr(colon + 1);
    colon = rest.find(':');
    std::string id = rest.substr(0, colon);
    std::string text = colon == std::string::npos ? "" : rest.substr(colon + 1);
    if (op == "speaker") {
        s_speaker_on = rest == "on";
    } else if (op == "ask") {
        speak(1);
        muse_hatch_turn_end();
        step();
        answer(ServiceFrameKind::Response, 200);
    } else if (op == "start") {
        event("delta.message_start", id, "text", text);
    } else if (op == "text") {
        event("delta.text_append", id, "text", text);
    } else if (op == "done") {
        event("delta.message_done", id, "display_text", text);
    } else if (op == "assistant") {
        event("message.assistant", id, "content", text);
    } else if (op == "speak") {
        start_tts();
        int open = 0;
        for (const stream_t &s : s_streams) {
            open += s.kind == K_TTS;
        }
        printf("%d", open);
        putchar('\0');
    } else if (op == "read") {
        read_reply(std::stoul(rest));
    } else if (op == "race") {
        race();
    }
}

int main(int argc, char **argv)
{
    std::string what = argc > 1 ? argv[1] : "";
    esp_log_level_set("*", ESP_LOG_NONE);
    muse_hatch_start();
    PsaCryptoBackend crypto;
    s_vm_end = new (heap_caps_malloc(sizeof(ClientSession), MALLOC_CAP_8BIT)) ClientSession(crypto);
    s_conn.session = s_vm_end;
    s_conn.next_id = 1;
    s_connected = true;

    if (what == "reply") {
        for (int i = 2; i < argc; i++) {
            reply_step(argv[i]);
        }
        fflush(stdout);
        _Exit(0);
    }

    int secs = what == "long" ? 30 : 2;
    speak(secs);
    if (what == "drop-early") {
        drop_connection("receive failed");
    } else if (what == "refuse-early") {
        answer(ServiceFrameKind::Response, 503);
    } else if (what == "cancel-early") {
        muse_hatch_turn_end();
        muse_hatch_turn_cancel();
        cmd_t cmd;
        xQueueReceive(s_cmds, &cmd, 0);
        handle(cmd);      /* the release, */
        record_note();    /* and the last of the note is due before the cancel is read */
    } else if (what != "talking") {
        s_vm_end->fail_last = what == "break-last";
        if (what == "cancel-last") {
            s_vm_end->on_last = [] { muse_hatch_turn_cancel(); };
        }
        muse_hatch_turn_end();
        step();
    }
    bool ended = what == "break-last" || what == "drop-early" ? false : s_vm_end->ended;
    size_t frames = ended ? (s_vm_end->body.size() - (sizeof(MUSE_HATCH_NOTE_HEAD) - 1)
                             - (sizeof(MUSE_HATCH_NOTE_TAIL) - 1)) / 4 * 3 / 2 : 0;
    if (what == "drop-late") {
        drop_connection("receive failed");
    } else if (what == "reset-late") {
        answer(ServiceFrameKind::Reset, 0);
    } else if (what == "refuse-late") {
        answer(ServiceFrameKind::Response, 503);
    } else if (what == "ack") {
        answer(ServiceFrameKind::Response, 200);
    }
    printf("ended=%d uploaded=%d", ended, muse_hatch_turn_uploaded());
    printf(" event=%s secs=%d\n", last_event(), (int)(frames / MIC_RATE));
    if (what == "next") {
        muse_hatch_turn_begin();
        printf("uploaded=%d\n", muse_hatch_turn_uploaded());
    }
    fflush(stdout);
    _Exit(0);
}

/* Not part of what's tested. */
extern "C" {
void muse_settings_hatch_host(char out[MUSE_HOST_MAX + 1]) { out[0] = '\0'; }
void muse_settings_hatch_vm(char out[MUSE_VM_MAX + 1]) { out[0] = '\0'; }
void muse_settings_hatch_token(char out[MUSE_TOKEN_MAX + 1]) { out[0] = '\0'; }
size_t muse_settings_hatch_token_len(void) { return 0; }
bool muse_settings_speaker_on(void) { return s_speaker_on; }
bool muse_wifi_connected(void) { return true; }
bool muse_link_hatch_linked(void) { return true; }
bool muse_link_hatch_vm(const char *, char *, size_t, char *, size_t, char **) { return false; }
int muse_hatch_api_find_vm(const char *, const char *, muse_hatch_vm_t *) { return -1; }
bool muse_hatch_configured(void) { return true; }
void muse_hatch_report(muse_hatch_state_t, const char *) { }
void mp3dec_init(mp3dec_t *) { }
int mp3dec_decode_frame(mp3dec_t *, const uint8_t *, int, mp3d_sample_t *, mp3dec_frame_info_t *) { return 0; }
extern const uint8_t _binary_test_reply_mp3_start[1] = {}, _binary_test_reply_mp3_end[1] = {};
}
