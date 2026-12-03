/*
 * server_link.c (서버 상시 연결) 를 가짜 WebSocket 으로 PC 에서 시험한다.
 * 서버 쪽 메시지 모양은 relay/geminirelay/device.py 머리말과 같다.
 *   ./run.sh
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_websocket_client.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "g711.h"
#include "server_link.h"

static int s_failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); s_failures++; } } while (0)

/* ---- 가짜 ESP-IDF ---- */

const char test_roots_pem[] __asm__("_binary_server_roots_pem_start") = "-----BEGIN CERTIFICATE-----";

const char *esp_err_to_name(esp_err_t code) { return code == ESP_OK ? "ESP_OK" : "ESP_ERR"; }
void vTaskDelay(TickType_t t) { (void)t; }
TickType_t xTaskGetTickCount(void) { return 0; }
BaseType_t xTaskCreate(void (*fn)(void *), const char *n, uint32_t st, void *a, int p, void *h)
{
    (void)fn; (void)n; (void)st; (void)a; (void)p; (void)h;
    return pdPASS;  /* 송신 태스크는 돌리지 않는다 — 보낼 상대 음성은 대기열에서 확인 */
}

static uint8_t s_caller_q[8192];
static size_t s_caller_q_len;
StreamBufferHandle_t xStreamBufferCreate(size_t size, size_t trigger) { (void)size; (void)trigger; return (StreamBufferHandle_t)2; }
size_t xStreamBufferSend(StreamBufferHandle_t b, const void *d, size_t len, TickType_t w)
{
    (void)b; (void)w;
    memcpy(s_caller_q + s_caller_q_len, d, len);
    s_caller_q_len += len;
    return len;
}
size_t xStreamBufferReceive(StreamBufferHandle_t b, void *d, size_t len, TickType_t w) { (void)b; (void)d; (void)len; (void)w; return 0; }

static char s_uri[256], s_headers[512];
static int s_reconnect_ms, s_pingpong_s;
static bool s_close_reconnect;
static esp_event_handler_t s_handler;
static struct esp_websocket_client { int unused; } s_client;
static char s_sent[8][256];
static int s_sent_n;

esp_websocket_client_handle_t esp_websocket_client_init(const esp_websocket_client_config_t *c)
{
    snprintf(s_uri, sizeof(s_uri), "%s", c->uri);
    snprintf(s_headers, sizeof(s_headers), "%s", c->headers ? c->headers : "");
    s_reconnect_ms = c->reconnect_timeout_ms;
    s_pingpong_s = c->pingpong_timeout_sec;
    s_close_reconnect = c->enable_close_reconnect && !c->disable_auto_reconnect;
    return &s_client;
}
esp_err_t esp_websocket_register_events(esp_websocket_client_handle_t c, esp_websocket_event_id_t id,
                                        esp_event_handler_t h, void *a)
{
    (void)c; (void)id; (void)a;
    s_handler = h;
    return ESP_OK;
}
esp_err_t esp_websocket_client_start(esp_websocket_client_handle_t c) { (void)c; return ESP_OK; }
int esp_websocket_client_send_text(esp_websocket_client_handle_t c, const char *d, int len, TickType_t t)
{
    (void)c; (void)t;
    if (s_sent_n < 8) {
        snprintf(s_sent[s_sent_n++], sizeof(s_sent[0]), "%.*s", len, d);
    }
    return len;
}
int esp_websocket_client_send_bin(esp_websocket_client_handle_t c, const char *d, int len, TickType_t t)
{
    (void)c; (void)d; (void)t;
    return len;
}

/* ---- 도우미 ---- */

static void fire(int32_t id, esp_websocket_event_data_t *d)
{
    s_handler(NULL, "WEBSOCKET_EVENTS", id, d);
}

/* 서버 프레임 하나를 piece 바이트씩 나눠 넣는다 (큰 프레임은 실제 클라이언트도 이렇게 나눠 준다) */
static void server_frame(uint8_t op, const void *data, int len, int piece)
{
    for (int off = 0; off < len || (len == 0 && off == 0); off += piece) {
        int n = len - off < piece ? len - off : piece;
        esp_websocket_event_data_t d = {
            .data_ptr = (const char *)data + off, .data_len = n, .fin = true, .op_code = op,
            .client = &s_client, .payload_len = len, .payload_offset = off,
        };
        fire(WEBSOCKET_EVENT_DATA, &d);
        if (len == 0) {
            break;
        }
    }
}

static void server_says(const char *json)
{
    server_frame(WS_TRANSPORT_OPCODES_TEXT, json, (int)strlen(json), 2048);
}

static int s_connects, s_disconnects;
static link_cmd_t s_cmds[8];
static char s_args[8][40];
static int s_cmd_n;
static void on_connected(void) { s_connects++; }
static void on_disconnected(void) { s_disconnects++; }
static void on_command(link_cmd_t cmd, const char *arg)
{
    s_cmds[s_cmd_n] = cmd;
    snprintf(s_args[s_cmd_n], sizeof(s_args[0]), "%s", arg);
    s_cmd_n++;
}

/* 폰으로 나갈 AI 음성을 1 프레임(60바이트 = 30샘플)씩 꺼내 μ-law 로 되돌린다 */
static size_t pull_all(uint8_t *ulaw_out, size_t max)
{
    size_t got = 0;
    uint8_t pcm[60];
    size_t n;
    while (got < max && (n = server_link_pull_ai_audio(pcm, sizeof(pcm))) > 0) {
        for (size_t i = 0; i + 1 < n; i += 2) {
            ulaw_out[got++] = g711_ulaw_encode((int16_t)(pcm[i] | (pcm[i + 1] << 8)));
        }
        if (n < sizeof(pcm)) {
            break;
        }
    }
    return got;
}

/* ---- 시험 ---- */

static void test_start(void)
{
    const server_link_callbacks_t cb = {on_connected, on_disconnected, on_command};
    CHECK(server_link_start("ftp://x", "k", &cb) == ESP_ERR_INVALID_ARG);
    CHECK(server_link_start("https://1-2-3-4.sslip.io//", "abc123", &cb) == ESP_OK);
    CHECK(strcmp(s_uri, "wss://1-2-3-4.sslip.io/v1/device") == 0);
    CHECK(strcmp(s_headers, "Authorization: Bearer abc123\r\n") == 0);
    CHECK(s_reconnect_ms > 0 && s_pingpong_s > 0);  /* 끊기면 스스로 다시 붙고, 죽은 연결은 끊는다 */
    CHECK(s_close_reconnect);                         /* 서버가 다시 켜지며 닫아도 다시 붙는다 */
    CHECK(server_link_start("http://10.0.0.5:8766", "abc123", &cb) == ESP_OK);
    CHECK(strcmp(s_uri, "ws://10.0.0.5:8766/v1/device") == 0);
}

static void test_connection(void)
{
    server_link_send("{\"type\":\"hello\"}");
    CHECK(s_sent_n == 0);  /* 연결 전에는 버린다 */
    esp_websocket_event_data_t d = {.client = &s_client};
    fire(WEBSOCKET_EVENT_CONNECTED, &d);
    CHECK(s_connects == 1 && server_link_connected());
    server_link_send("{\"type\":\"hello\"}");
    CHECK(s_sent_n == 1 && strcmp(s_sent[0], "{\"type\":\"hello\"}") == 0);
}

static void test_commands(void)
{
    server_says("{\"type\":\"answer\"}");
    server_says("{\"type\":\"dial\",\"number\":\"021234567\"}");
    server_says("{\"type\":\"dtmf\",\"keys\":\"1#\"}");
    server_says("{\"type\":\"hangup\"}");
    server_says("{\"type\":\"what\"}");
    /* 한 프레임이 두 번에 나뉘어 와도 */
    server_frame(WS_TRANSPORT_OPCODES_TEXT, "{\"type\":\"transfer\"}", 19, 7);
    CHECK(s_cmd_n == 5);
    CHECK(s_cmds[0] == LINK_CMD_ANSWER);
    CHECK(s_cmds[1] == LINK_CMD_DIAL && strcmp(s_args[1], "021234567") == 0);
    CHECK(s_cmds[2] == LINK_CMD_DTMF && strcmp(s_args[2], "1#") == 0);
    CHECK(s_cmds[3] == LINK_CMD_HANGUP);
    CHECK(s_cmds[4] == LINK_CMD_TRANSFER);
}

static void test_audio(void)
{
    static uint8_t ulaw[4000], out[8000];
    for (size_t i = 0; i < sizeof(ulaw); i++) {
        ulaw[i] = (uint8_t)(0x10 + i % 100);
    }

    /* AI 통화 전: 음성은 버리고, 상대 음성도 보내지 않는다 */
    server_frame(WS_TRANSPORT_OPCODES_BINARY, ulaw, 800, 2048);
    CHECK(server_link_pending_ai_audio() == 0);
    uint8_t pcm[480] = {0};
    server_link_push_caller_audio(pcm, sizeof(pcm));
    CHECK(s_caller_q_len == 0);

    server_link_audio_start();
    /* 상대 음성: 16bit PCM → μ-law (절반 크기) */
    for (int i = 0; i < 240; i++) {
        int16_t v = (int16_t)(i * 100 - 12000);
        pcm[2 * i] = (uint8_t)(v & 0xFF);
        pcm[2 * i + 1] = (uint8_t)((uint16_t)v >> 8);
    }
    server_link_push_caller_audio(pcm, sizeof(pcm));
    CHECK(s_caller_q_len == 240 && s_caller_q[0] == g711_ulaw_encode(-12000));

    /* 지터 버퍼: 0.3초(2400바이트) 모이기 전에는 무음 */
    server_frame(WS_TRANSPORT_OPCODES_BINARY, ulaw, 800, 2048);
    server_frame(WS_TRANSPORT_OPCODES_BINARY, ulaw + 800, 800, 2048);
    CHECK(server_link_pull_ai_audio(pcm, 60) == 0);
    server_frame(WS_TRANSPORT_OPCODES_BINARY, ulaw + 1600, 800, 2048);
    CHECK(server_link_pending_ai_audio() == 2400);
    size_t got = pull_all(out, sizeof(out));
    CHECK(got == 2400 && memcmp(out, ulaw, 2400) == 0);  /* 받은 그대로 폰으로 */

    /* 말하는 도중 바닥남 → 끊김 1번, 문턱이 0.2초 늘어난다 */
    link_stats_t st;
    server_link_get_stats(&st);
    CHECK(st.underruns == 1 && st.prebuffer_ms == 500);

    /* 말 끝(turn_end): 문턱 아래여도 남은 것을 내보낸다 */
    server_frame(WS_TRANSPORT_OPCODES_BINARY, ulaw, 300, 2048);
    CHECK(server_link_pull_ai_audio(pcm, 60) == 0);
    server_says("{\"type\":\"turn_end\"}");
    got = pull_all(out, sizeof(out));
    CHECK(got == 300);
    server_link_get_stats(&st);
    CHECK(st.underruns == 1);  /* 말 끝에서 바닥난 것은 끊김이 아니다 */

    /* 끼어들기(clear): 남은 AI 음성을 버린다 */
    server_frame(WS_TRANSPORT_OPCODES_BINARY, ulaw, 4000, 2048);  /* 큰 프레임도 나뉘어 와서 모두 들어간다 */
    CHECK(server_link_pending_ai_audio() == 4000);
    server_says("{\"type\":\"clear\"}");
    CHECK(server_link_pending_ai_audio() == 0);

    server_link_audio_stop();
    server_frame(WS_TRANSPORT_OPCODES_BINARY, ulaw, 800, 2048);
    CHECK(server_link_pending_ai_audio() == 0);
}

static void test_disconnect(void)
{
    esp_websocket_event_data_t d = {.client = &s_client};
    fire(WEBSOCKET_EVENT_DISCONNECTED, &d);
    fire(WEBSOCKET_EVENT_CLOSED, &d);
    CHECK(s_disconnects == 1 && !server_link_connected());  /* 다시 붙으려다 실패할 때마다 부르지 않는다 */
    d.error_handle.esp_ws_handshake_status_code = 403;
    fire(WEBSOCKET_EVENT_ERROR, &d);
    int before = s_sent_n;
    server_link_send("{\"type\":\"x\"}");
    CHECK(s_sent_n == before);
    fire(WEBSOCKET_EVENT_CONNECTED, &d);
    CHECK(s_connects == 2 && server_link_connected());
}

int main(void)
{
    test_start();
    test_connection();
    test_commands();
    test_audio();
    test_disconnect();
    if (s_failures) {
        printf("%d FAILED\n", s_failures);
        return 1;
    }
    printf("server_link tests passed\n");
    return 0;
}
