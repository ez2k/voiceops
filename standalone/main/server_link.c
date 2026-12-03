#include "server_link.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

#include "g711.h"
#include "pcm_ring.h"

#define TAG "link"

#define ULAW_PER_MS        8       /* μ-law 8kHz: 1ms = 8바이트 */
#define SEND_CHUNK_BYTES   800     /* 상대 음성 100ms 씩 보낸다 (블루투스와 무선을 나눠 쓰니 횟수를 줄인다) */
#define CALLER_BUF_BYTES   2400    /* 상대 음성 대기열 0.3초 */
#define AI_RING_BYTES      16000   /* AI 음성 대기열 2초. 차면 서버 수신을 잠시 멈춘다 (서버는 1초만 앞서 보낸다) */
#define PREBUFFER_MIN      2400    /* 지터 버퍼: AI 음성을 0.3초 모은 뒤 내보내기 시작 (Wi-Fi 출렁임 흡수) */
#define PREBUFFER_STEP     1600    /* 말하는 도중 바닥나면 0.2초씩 더 모은다 (적응형) */
#define PREBUFFER_MAX      9600    /* 최대 1.2초 */
#define TEXT_MAX           256     /* 서버 명령 JSON 한 개 */
#define AUDIO_SEND_TIMEOUT pdMS_TO_TICKS(5000)  /* 통화 중 패킷을 잃으면 TCP 재전송에 1~2초가 걸린다 — 그 사이 끊지 않게 */
#define TEXT_SEND_TIMEOUT  pdMS_TO_TICKS(2000)

/* 서버 루트 인증서 (server_roots.pem): 서버 앞의 Caddy 가 받는 Let's Encrypt 인증서의 루트 */
extern const char server_roots_pem[] asm("_binary_server_roots_pem_start");

static server_link_callbacks_t s_cb;
static char s_uri[160];
static char s_headers[176];
static esp_websocket_client_handle_t s_ws;
static volatile bool s_connected;
static volatile bool s_audio_on;    /* AI 통화 음성을 주고받는 중 */

static StreamBufferHandle_t s_caller_audio;   /* μ-law */
static pcm_ring_t s_ai_audio;                 /* μ-law */
static volatile bool s_playing;     /* 지터 버퍼가 차서 AI 음성을 내보내는 중 */
static volatile bool s_turn_done;   /* AI 가 이번 말을 마쳤다 → 남은 음성은 문턱 아래여도 내보낸다 */
static volatile uint32_t s_rx_bytes, s_underruns, s_send_fails;
static volatile size_t s_prebuffer = PREBUFFER_MIN;

static bool s_rx_binary;            /* 지금 받는 프레임이 음성인가 */
static char s_text[TEXT_MAX];
static size_t s_text_len;
static bool s_text_overflow;

/* ---- 보내기 ---- */

void server_link_send(const char *json)
{
    if (!s_connected) {
        return;
    }
    if (esp_websocket_client_send_text(s_ws, json, (int)strlen(json), TEXT_SEND_TIMEOUT) < 0) {
        s_send_fails++;
        ESP_LOGW(TAG, "보내지 못함: %s", json);
    }
}

/* 상대 음성(μ-law)을 100ms 씩 모아 보내는 태스크 */
static void sender_task(void *arg)
{
    static uint8_t ulaw[SEND_CHUNK_BYTES];
    for (;;) {
        size_t n = xStreamBufferReceive(s_caller_audio, ulaw, sizeof(ulaw), portMAX_DELAY);
        if (n == 0 || !s_audio_on || !s_connected) {
            continue;
        }
        if (esp_websocket_client_send_bin(s_ws, (const char *)ulaw, (int)n, AUDIO_SEND_TIMEOUT) < 0) {
            s_send_fails++;
        }
    }
}

/* ---- 받기 ---- */

static void on_ai_audio(const uint8_t *bytes, size_t len)
{
    s_turn_done = false;
    /* 서버가 실시간 속도로 보내지만, 대기열이 차면 여기서 기다리고 그동안 서버 수신도 멈춘다 */
    while (len > 0 && s_audio_on) {
        size_t n = pcm_ring_write(&s_ai_audio, bytes, len);
        bytes += n;
        len -= n;
        if (len > 0) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

static void on_text(const char *json)
{
    cJSON *root = cJSON_Parse(json);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "type"));
    if (type == NULL) {
        ESP_LOGW(TAG, "알 수 없는 메시지: %s", json);
    } else if (strcmp(type, "clear") == 0) {  /* 상대가 끼어들었다: 남은 AI 음성을 버린다 */
        pcm_ring_clear(&s_ai_audio);
        s_playing = false;
    } else if (strcmp(type, "turn_end") == 0) {
        s_turn_done = true;
    } else {
        ESP_LOGI(TAG, "서버: %s", json);
        const char *number = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "number"));
        const char *keys = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "keys"));
        if (strcmp(type, "answer") == 0) {
            s_cb.on_command(LINK_CMD_ANSWER, "");
        } else if (strcmp(type, "dial") == 0) {
            s_cb.on_command(LINK_CMD_DIAL, number ? number : "");
        } else if (strcmp(type, "hangup") == 0) {
            s_cb.on_command(LINK_CMD_HANGUP, "");
        } else if (strcmp(type, "transfer") == 0) {
            s_cb.on_command(LINK_CMD_TRANSFER, "");
        } else if (strcmp(type, "dtmf") == 0) {
            s_cb.on_command(LINK_CMD_DTMF, keys ? keys : "");
        }
    }
    cJSON_Delete(root);
}

static void ws_event(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    const esp_websocket_event_data_t *d = event_data;

    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        s_connected = true;
        ESP_LOGI(TAG, "서버에 연결됨");
        s_cb.on_connected();
        break;

    case WEBSOCKET_EVENT_DATA:
        s_rx_bytes += (uint32_t)d->data_len;
        if (d->op_code == WS_TRANSPORT_OPCODES_CLOSE) {
            /* 서버가 닫으며 이유를 알려 준다. 앞 2바이트는 상태 코드. */
            int text_len = d->data_len > 2 ? d->data_len - 2 : 0;
            ESP_LOGW(TAG, "서버가 닫음: %.*s", text_len, text_len ? d->data_ptr + 2 : "");
            break;
        }
        if (d->op_code != WS_TRANSPORT_OPCODES_TEXT && d->op_code != WS_TRANSPORT_OPCODES_BINARY &&
            d->op_code != WS_TRANSPORT_OPCODES_CONT) {
            break;  /* ping/pong */
        }
        if (d->payload_offset == 0 && d->op_code != WS_TRANSPORT_OPCODES_CONT) {  /* 새 프레임 */
            s_rx_binary = d->op_code == WS_TRANSPORT_OPCODES_BINARY;
            s_text_len = 0;
            s_text_overflow = false;
        }
        if (s_rx_binary) {
            on_ai_audio((const uint8_t *)d->data_ptr, (size_t)d->data_len);
            break;
        }
        if (s_text_len + (size_t)d->data_len < sizeof(s_text)) {
            memcpy(s_text + s_text_len, d->data_ptr, (size_t)d->data_len);
            s_text_len += (size_t)d->data_len;
        } else {
            s_text_overflow = true;
        }
        if (d->fin && d->payload_offset + d->data_len >= d->payload_len) {
            if (s_text_overflow) {
                ESP_LOGW(TAG, "너무 긴 메시지를 건너뜀");
            } else {
                s_text[s_text_len] = '\0';
                on_text(s_text);
            }
        }
        break;

    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
        if (s_connected) {
            s_connected = false;
            ESP_LOGW(TAG, "서버 연결 끊김 — 다시 연결합니다");
            s_cb.on_disconnected();
        }
        break;

    case WEBSOCKET_EVENT_ERROR:
        if (d->error_handle.esp_ws_handshake_status_code != 0) {
            /* 403 = 접속 키가 틀림, 404 = 서버 주소(또는 서버 버전)가 맞지 않음 */
            ESP_LOGE(TAG, "서버가 연결을 거절했습니다 (HTTP %d) — 서버 주소와 접속 키를 확인하세요",
                     d->error_handle.esp_ws_handshake_status_code);
        }
        break;

    default:
        break;
    }
}

/* ---- 공개 함수 ---- */

esp_err_t server_link_start(const char *server, const char *key, const server_link_callbacks_t *callbacks)
{
    const char *scheme, *rest;
    if (strncmp(server, "https://", 8) == 0) {
        scheme = "wss://";
        rest = server + 8;
    } else if (strncmp(server, "http://", 7) == 0) {
        scheme = "ws://";
        rest = server + 7;
    } else {
        return ESP_ERR_INVALID_ARG;
    }
    int host_len = (int)strlen(rest);
    while (host_len > 0 && rest[host_len - 1] == '/') {
        host_len--;
    }
    snprintf(s_uri, sizeof(s_uri), "%s%.*s/v1/device", scheme, host_len, rest);
    snprintf(s_headers, sizeof(s_headers), "Authorization: Bearer %s\r\n", key);
    s_cb = *callbacks;

    s_caller_audio = xStreamBufferCreate(CALLER_BUF_BYTES, SEND_CHUNK_BYTES);
    if (s_caller_audio == NULL || !pcm_ring_init(&s_ai_audio, AI_RING_BYTES)) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(sender_task, "link_tx", 3072, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    const esp_websocket_client_config_t cfg = {
        .uri = s_uri,
        .headers = s_headers,
        .buffer_size = 2048,
        .task_stack = 6144,
        .task_prio = 5,
        .cert_pem = server_roots_pem,  /* ws:// (TLS 없음) 이면 쓰이지 않는다 */
        .reconnect_timeout_ms = 5000,
        .enable_close_reconnect = true,  /* 서버가 다시 켜지며 깔끔히 닫아도 다시 붙는다 (기본은 멈춤) */
        .network_timeout_ms = 10000,
        .ping_interval_sec = 10,
        .pingpong_timeout_sec = 30,    /* 응답 없는 연결은 30초 안에 끊고 다시 붙는다 */
        .keep_alive_enable = true,
    };
    s_ws = esp_websocket_client_init(&cfg);
    if (s_ws == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, ws_event, NULL);
    ESP_LOGI(TAG, "서버: %s", s_uri);
    return esp_websocket_client_start(s_ws);
}

bool server_link_connected(void)
{
    return s_connected;
}

void server_link_audio_start(void)
{
    pcm_ring_clear(&s_ai_audio);
    s_playing = false;
    s_turn_done = false;
    s_prebuffer = PREBUFFER_MIN;
    s_underruns = 0;
    s_audio_on = true;
}

void server_link_audio_stop(void)
{
    s_audio_on = false;
    pcm_ring_clear(&s_ai_audio);
}

void server_link_push_caller_audio(const uint8_t *pcm, size_t len)
{
    if (!s_audio_on) {
        return;
    }
    uint8_t ulaw[120];
    size_t n = 0;
    for (size_t i = 0; i + 1 < len; i += 2) {
        ulaw[n++] = g711_ulaw_encode((int16_t)(pcm[i] | (pcm[i + 1] << 8)));  /* 16bit little-endian */
        if (n == sizeof(ulaw)) {
            xStreamBufferSend(s_caller_audio, ulaw, n, 0);
            n = 0;
        }
    }
    if (n > 0) {
        xStreamBufferSend(s_caller_audio, ulaw, n, 0);
    }
}

size_t server_link_pull_ai_audio(uint8_t *pcm, size_t len)
{
    const size_t want = len / 2;  /* PCM 2바이트 = μ-law 1바이트 */
    /* 지터 버퍼: 문턱만큼 모이기 전에는 무음. 말의 끝부분은 문턱 아래여도 바로 내보낸다. */
    if (!s_playing) {
        size_t have = pcm_ring_count(&s_ai_audio);
        if (have < s_prebuffer && !(s_turn_done && have > 0)) {
            return 0;
        }
        s_playing = true;
    }
    uint8_t ulaw[120];
    size_t done = 0;
    while (done < want) {
        size_t k = want - done < sizeof(ulaw) ? want - done : sizeof(ulaw);
        size_t n = pcm_ring_read(&s_ai_audio, ulaw, k);
        for (size_t i = 0; i < n; i++) {
            int16_t v = g711_ulaw_decode(ulaw[i]);
            pcm[2 * (done + i)] = (uint8_t)(v & 0xFF);
            pcm[2 * (done + i) + 1] = (uint8_t)((uint16_t)v >> 8);
        }
        done += n;
        if (n < k) {
            break;
        }
    }
    if (done < want) {
        s_playing = false;  /* 바닥났다 → 다시 모은다 */
        if (!s_turn_done) {
            s_underruns++;  /* 말하는 도중에 음성이 늦게 왔다 (네트워크가 못 따라옴) */
            size_t next = s_prebuffer + PREBUFFER_STEP;
            s_prebuffer = next < PREBUFFER_MAX ? next : PREBUFFER_MAX;  /* 지연↑ 끊김↓ */
        }
    }
    return done * 2;
}

size_t server_link_pending_ai_audio(void)
{
    return pcm_ring_count(&s_ai_audio);
}

void server_link_get_stats(link_stats_t *st)
{
    st->rx_bytes = s_rx_bytes;
    st->underruns = s_underruns;
    st->send_fails = s_send_fails;
    st->ai_buffered_ms = (uint32_t)(pcm_ring_count(&s_ai_audio) / ULAW_PER_MS);
    st->prebuffer_ms = (uint32_t)(s_prebuffer / ULAW_PER_MS);
}
