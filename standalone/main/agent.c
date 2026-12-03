#include "agent.h"

#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "phone.h"
#include "server_link.h"
#include "wifi.h"

#define TAG                 "agent"
#define DEVICE_NAME         "AI CallBridge"
#define HANDOFF_TIMEOUT_MS  15000   /* 끊기·인계 전에 AI 음성이 다 나가기를 기다리는 최대 시간 */
#define STATS_LOG_MS        5000
#define TICK_MS             200
#define AUDIO_WAIT_MS       2000    /* AI 통화가 연결됐는데 폰이 음성 채널을 이만큼 안 열면 직접 연다 */
#define AUDIO_GIVE_UP_MS    15000   /* 그래도 안 열리면 사람에게 넘긴다 */
#define SETUP_END_MS        1500    /* 울림·걸기가 끝났는데 이만큼 통화가 연결되지 않으면 끝난 전화로 본다 */
#define AUDIO_BACK_MS       3000    /* AI 통화 중 음성 채널이 닫히고 이만큼 다시 안 열리면 사람이 폰으로 가져간 것 */

typedef enum {
    MSG_PHONE,
    MSG_LINK_UP,
    MSG_LINK_DOWN,
    MSG_COMMAND,
} msg_kind_t;

typedef struct {
    msg_kind_t kind;
    int evt;            /* phone_event_type_t 또는 link_cmd_t */
    int value;
    char text[40];
} agent_msg_t;

static QueueHandle_t s_queue;
static volatile bool s_ai_live;  /* AI 가 지금 통화 음성을 맡고 있다 (블루투스 태스크가 읽는다) */
static int s_phone_conn;         /* 폰 블루투스 연결 상태 (esp_hf_client_connection_state_t) */

/* 이번 전화 상태 (agent 태스크만 만진다) */
static bool s_incoming;          /* 전화가 울리는 중 */
static bool s_outgoing;          /* 거는 중 (AI 또는 사람) */
static bool s_ai;                /* AI 가 맡은 통화 (서버가 받으라고/걸라고 했다) */
static bool s_call_active;       /* 통화가 연결돼 있다 */
static bool s_audio_on;          /* 통화 음성 채널이 열려 있다 (벨소리·신호음 때문에 연결 전에 열리기도 한다) */
static bool s_ai_started;        /* 이번 통화에서 AI 음성을 시작했다 (서버에 알렸다) */
static bool s_audio_requested;   /* 음성 채널을 직접 열어 달라고 했다 (한 번만) */
static bool s_handing_over;      /* 우리가 소리를 폰 본체로 넘기는 중 (음성 채널이 닫혀도 사람이 가져간 것이 아니다) */
static TickType_t s_active_at;
static TickType_t s_audio_lost_at; /* 0 이 아니면: AI 통화 중 음성 채널이 닫힌 시각 */
static TickType_t s_setup_end_at;  /* 0 이 아니면: 울림·걸기가 끝난 시각 (통화 연결을 기다린다) */
static char s_number[32];

static void post(const agent_msg_t *m)
{
    if (xQueueSend(s_queue, m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "event queue full");
    }
}

/* ---- 콜백 (다른 태스크) → 큐 ---- */

static void on_phone_event(const phone_event_t *e)
{
    agent_msg_t m = {.kind = MSG_PHONE, .evt = e->type, .value = e->value};
    if (e->text != NULL) {
        strlcpy(m.text, e->text, sizeof(m.text));
    }
    post(&m);
}

static void on_phone_rx_audio(const uint8_t *pcm, size_t len)
{
    if (s_ai_live) {
        server_link_push_caller_audio(pcm, len);
    }
}

static size_t fill_phone_tx_audio(uint8_t *pcm, size_t len)
{
    return s_ai_live ? server_link_pull_ai_audio(pcm, len) : 0;
}

static void on_link_up(void)
{
    const agent_msg_t m = {.kind = MSG_LINK_UP};
    post(&m);
}

static void on_link_down(void)
{
    const agent_msg_t m = {.kind = MSG_LINK_DOWN};
    post(&m);
}

static void on_command(link_cmd_t cmd, const char *arg)
{
    agent_msg_t m = {.kind = MSG_COMMAND, .evt = cmd};
    strlcpy(m.text, arg, sizeof(m.text));
    post(&m);
}

/* ---- 서버로 알리기 ---- */

/* 번호에는 숫자·+·*·# 만 남긴다 (JSON 에 그대로 넣으므로) */
static void clean_number(char *out, size_t size, const char *in)
{
    size_t n = 0;
    for (; *in && n + 1 < size; in++) {
        if ((*in >= '0' && *in <= '9') || *in == '+' || *in == '*' || *in == '#') {
            out[n++] = *in;
        }
    }
    out[n] = '\0';
}

static void send_call(const char *state)
{
    char json[128];
    if (strcmp(state, "ringing") == 0) {
        snprintf(json, sizeof(json), "{\"type\":\"call\",\"state\":\"ringing\",\"number\":\"%s\"}", s_number);
    } else if (strcmp(state, "ended") == 0) {
        snprintf(json, sizeof(json), "{\"type\":\"call\",\"state\":\"ended\"}");
    } else {
        snprintf(json, sizeof(json), "{\"type\":\"call\",\"state\":\"%s\",\"ai\":%s}", state, s_ai ? "true" : "false");
    }
    server_link_send(json);
}

static void send_error(const char *message)
{
    char json[128];
    snprintf(json, sizeof(json), "{\"type\":\"error\",\"message\":\"%s\"}", message);
    server_link_send(json);
}

static void send_hello(void)
{
    char json[160];
    snprintf(json, sizeof(json), "{\"type\":\"hello\",\"version\":\"%s\",\"phone\":\"%s\"}",
             esp_app_get_description()->version, phone_conn_state_name(s_phone_conn));
    server_link_send(json);
}

/* ---- 통화 흐름 (agent 태스크) ---- */

static void log_heap(const char *when)
{
    ESP_LOGI(TAG, "heap %s: free=%u min=%u", when,
             (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size());
}

static bool in_call(void)
{
    return s_incoming || s_outgoing || s_call_active;
}

static void reset_call(void)
{
    s_incoming = false;
    s_outgoing = false;
    s_ai = false;
    s_call_active = false;
    s_ai_started = false;
    s_audio_requested = false;
    s_handing_over = false;
    s_setup_end_at = 0;
    s_audio_lost_at = 0;
    s_number[0] = '\0';
}

static void stop_ai(void)
{
    s_ai_live = false;
    server_link_audio_stop();
}

static void end_call(void)
{
    stop_ai();
    send_call("ended");
    reset_call();
    ESP_LOGI(TAG, "통화 끝");
}

/* AI 통화가 연결됐고 음성 채널이 열렸으면 AI 음성을 흘린다. 처음이면 서버에 알린다 (서버가 첫 인사를 시작한다).
 * 받는 순간 폰이 음성 채널을 닫았다 다시 여는 경우가 있다 → 그때는 하던 대로 이어 간다. */
static void start_ai_audio(void)
{
    if (!s_ai || !s_call_active || !s_audio_on || s_ai_live) {
        return;
    }
    s_audio_lost_at = 0;
    if (s_ai_started) {
        s_ai_live = true;
        ESP_LOGI(TAG, "음성 채널이 다시 열려 AI 응대를 이어 갑니다");
        return;
    }
    server_link_audio_start();
    s_ai_started = true;
    s_ai_live = true;
    send_call("active");
    ESP_LOGI(TAG, "AI 응대 시작");
    log_heap("call start");
}

/* 소리를 폰 본체로 넘긴다 (통화는 유지). 연결돼 있으면 서버에 사람 통화라고 알린다. */
static void hand_over(void)
{
    const bool was_ai = s_ai;
    s_ai = false;
    stop_ai();
    if (s_audio_on) {
        s_handing_over = true;
        phone_audio_disconnect();
    }
    if (was_ai && s_call_active) {
        send_call("active");  /* ai=false */
    }
}

/* AI 가 하던 말(작별 인사, "연결해 드리겠습니다")이 다 나갈 때까지 기다린다. */
static void wait_ai_quiet(void)
{
    const TickType_t start = xTaskGetTickCount();
    while (s_ai_live && server_link_pending_ai_audio() > 0 &&
           xTaskGetTickCount() - start < pdMS_TO_TICKS(HANDOFF_TIMEOUT_MS)) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    vTaskDelay(pdMS_TO_TICKS(300));
}

/* AI 통화가 연결됐는데 폰이 소리를 본체에 둔 채 음성 채널을 안 여는 경우가 있다 → 한 번 직접 연다.
 * 그래도 안 열리면 사람에게 넘긴다. AI 가 말하던 중에 닫혀 다시 안 열리면 사람이 폰에서 가져간 것이다
 * (그때는 다시 가져오지 않는다). */
static void check_ai_audio(void)
{
    if (!s_ai || !s_call_active || s_audio_on) {
        return;
    }
    if (s_ai_started) {
        if (s_audio_lost_at != 0 && xTaskGetTickCount() - s_audio_lost_at >= pdMS_TO_TICKS(AUDIO_BACK_MS)) {
            ESP_LOGW(TAG, "폰에서 소리를 가져갔습니다 — 사람이 통화합니다");
            hand_over();
        }
        return;
    }
    const TickType_t waited = xTaskGetTickCount() - s_active_at;
    if (!s_audio_requested && waited >= pdMS_TO_TICKS(AUDIO_WAIT_MS)) {
        s_audio_requested = true;
        ESP_LOGW(TAG, "폰이 음성 채널을 열지 않아 직접 엽니다");
        phone_audio_connect();
    } else if (waited >= pdMS_TO_TICKS(AUDIO_GIVE_UP_MS)) {
        ESP_LOGE(TAG, "음성 채널이 열리지 않아 사람에게 넘깁니다");
        hand_over();
    }
}

/* 울림·걸기가 끝났는데 통화가 연결되지 않았다 = 받지 않은(못한) 전화 */
static void check_setup_end(void)
{
    if (s_setup_end_at != 0 && !s_call_active &&
        xTaskGetTickCount() - s_setup_end_at >= pdMS_TO_TICKS(SETUP_END_MS)) {
        end_call();
    }
}

static void handle_command(const agent_msg_t *m)
{
    esp_err_t err;
    switch ((link_cmd_t)m->evt) {
    case LINK_CMD_ANSWER:
        if (!s_incoming || s_call_active) {
            ESP_LOGW(TAG, "받을 전화가 없습니다 (이미 받았거나 끊겼다)");
            break;
        }
        s_ai = true;
        err = phone_answer();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "전화를 받지 못했습니다: %s", esp_err_to_name(err));
            s_ai = false;
            send_error("전화를 받지 못했습니다");
            break;
        }
        ESP_LOGI(TAG, "AI 가 전화를 받습니다");
        break;
    case LINK_CMD_DIAL:
        if (in_call()) {
            send_error("통화 중입니다");
            break;
        }
        reset_call();
        s_ai = true;
        s_outgoing = true;
        err = phone_dial(m->text);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "전화를 걸지 못했습니다: %s", esp_err_to_name(err));
            reset_call();
            send_error("폰이 전화를 걸지 못했습니다");
            break;
        }
        clean_number(s_number, sizeof(s_number), m->text);
        ESP_LOGI(TAG, "AI 가 전화를 겁니다: %s", s_number);
        break;
    case LINK_CMD_HANGUP:
        ESP_LOGI(TAG, "통화를 끝냅니다");
        wait_ai_quiet();
        phone_hangup();
        break;
    case LINK_CMD_TRANSFER:
        ESP_LOGW(TAG, "사람에게 인계 — 폰을 들고 이어서 통화하세요");
        wait_ai_quiet();
        hand_over();
        break;
    case LINK_CMD_DTMF:
        ESP_LOGI(TAG, "키 누르기: %s", m->text);
        phone_dtmf(m->text);
        break;
    }
}

static void handle_phone(const agent_msg_t *m)
{
    switch ((phone_event_type_t)m->evt) {
    case PHONE_EVT_READY:
        ESP_LOGI(TAG, "블루투스 준비됨 (%s)", m->text);
        break;
    case PHONE_EVT_PAIRING:
        if (m->value) {
            ESP_LOGI(TAG, "페어링 모드: 폰의 블루투스 설정에서 \"" DEVICE_NAME "\" 를 선택하세요");
        }
        break;
    case PHONE_EVT_PAIRED:
        ESP_LOGI(TAG, "페어링 완료: %s", m->text);
        break;
    case PHONE_EVT_PAIR_FAILED:
        ESP_LOGW(TAG, "페어링 실패: %s (%d)", m->text, m->value);
        break;
    case PHONE_EVT_CONN: {
        s_phone_conn = m->value;
        ESP_LOGI(TAG, "폰 연결 상태: %s %s", phone_conn_state_name(m->value), m->text);
        char json[64];
        snprintf(json, sizeof(json), "{\"type\":\"phone\",\"state\":\"%s\"}", phone_conn_state_name(m->value));
        server_link_send(json);
        break;
    }
    case PHONE_EVT_CALLSETUP:
        ESP_LOGI(TAG, "callsetup=%d", m->value);
        if (m->value == 1 && !in_call()) {
            reset_call();
            s_incoming = true;
            ESP_LOGI(TAG, "전화가 옵니다");
            send_call("ringing");
        } else if ((m->value == 2 || m->value == 3) && !s_call_active) {
            /* 2 = 거는 중, 3 = 상대 쪽 벨이 울리는 중 */
            s_setup_end_at = 0;
            if (!s_outgoing) {  /* 사람이 폰에서 거는 전화: 소리는 폰 본체로 (그대로 두면 신호음을 못 듣는다) */
                reset_call();
                s_outgoing = true;
                ESP_LOGI(TAG, "폰에서 거는 전화 — 소리는 폰 본체로");
                if (s_audio_on) {
                    phone_audio_disconnect();
                }
                send_call("dialing");
            } else if (m->value == 2) {
                send_call("dialing");  /* AI 가 거는 전화: 신호음도 이 기기로 받아 두었다가, 받으면 바로 AI 가 말한다 */
            }
        } else if (m->value == 0 && !s_call_active && in_call()) {
            s_setup_end_at = xTaskGetTickCount();  /* 곧 통화가 연결되거나(CALL=1), 아니면 끝난 전화 */
        }
        break;
    case PHONE_EVT_CLIP: {
        char number[sizeof(s_number)];
        clean_number(number, sizeof(number), m->text);
        if (s_incoming && strcmp(number, s_number) != 0) {
            strlcpy(s_number, number, sizeof(s_number));
            ESP_LOGI(TAG, "발신 번호: %s", s_number);
            send_call("ringing");
        }
        break;
    }
    case PHONE_EVT_RING:
        ESP_LOGI(TAG, "벨");
        break;
    case PHONE_EVT_CALL:
        if (m->value != 0 && !s_call_active) {
            s_call_active = true;
            s_active_at = xTaskGetTickCount();
            s_setup_end_at = 0;
            ESP_LOGI(TAG, "통화 연결");
            if (s_ai) {
                start_ai_audio();  /* 음성 채널이 아직이면 열릴 때 시작한다 */
            } else {
                if (s_audio_on) {
                    ESP_LOGI(TAG, "사람이 받은 통화 — 소리를 폰 본체로 돌립니다");
                    phone_audio_disconnect();
                }
                send_call("active");  /* ai=false */
            }
        } else if (m->value == 0 && in_call()) {
            end_call();
        }
        break;
    case PHONE_EVT_AUDIO_ON:
        s_audio_on = true;
        if (m->value != 8000) {
            ESP_LOGE(TAG, "지원하지 않는 통화 음성 %dHz", m->value);
        }
        if (s_ai) {
            start_ai_audio();  /* 통화 전이면 (AI 가 건 전화의 신호음) 연결될 때까지 기다린다 */
        } else if (s_outgoing || s_call_active) {
            ESP_LOGI(TAG, "사람 통화 — 소리를 폰 본체로 돌립니다");
            phone_audio_disconnect();
        } else {
            ESP_LOGI(TAG, "음성 채널 열림 (벨소리) — 받을 때까지 대기");
        }
        break;
    case PHONE_EVT_AUDIO_OFF:
        s_audio_on = false;
        if (s_ai_live && !s_handing_over) {  /* 잠깐 닫혔다 다시 열리는지 본다 (check_ai_audio) */
            s_ai_live = false;
            s_audio_lost_at = xTaskGetTickCount();
        }
        s_handing_over = false;
        break;
    case PHONE_EVT_AUDIO_UNSUPPORTED:
        ESP_LOGE(TAG, "지원하지 않는 통화 코덱: %s", m->text);
        break;
    default:
        break;
    }
}

/* 서버 연결이 끊겼다: AI 가 맡은 통화는 사람에게 (걸던 전화는 끊는다) */
static void on_link_lost(void)
{
    if (!s_ai) {
        return;
    }
    if (s_call_active || s_incoming) {
        ESP_LOGE(TAG, "서버 연결이 끊겨 사람에게 넘깁니다");
        hand_over();
    } else {
        ESP_LOGE(TAG, "서버 연결이 끊겨 걸던 전화를 끊습니다");
        phone_hangup();
    }
}

/* 통화 중 5초마다: 메모리, 서버 수신 속도, AI 음성 끊김, 블루투스 음성 구간 */
static void log_call_stats(void)
{
    static uint32_t last_rx;
    static TickType_t last_tick;
    link_stats_t st;
    server_link_get_stats(&st);
    TickType_t now = xTaskGetTickCount();
    uint32_t ms = (uint32_t)((now - last_tick) * portTICK_PERIOD_MS);
    uint32_t rx = st.rx_bytes >= last_rx ? st.rx_bytes - last_rx : st.rx_bytes;
    phone_audio_stats_t sco;
    phone_get_audio_stats(&sco, true);
    ESP_LOGI(TAG, "call stats: heap free=%u min=%u big=%u | ai rx=%uKB/s buffered=%ums prebuf=%ums underruns=%u send_fails=%u wifi=%ddBm",
             (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
             (unsigned)(ms ? rx / ms : 0), (unsigned)st.ai_buffered_ms, (unsigned)st.prebuffer_ms,
             (unsigned)st.underruns, (unsigned)st.send_fails, wifi_rssi());
    /* 블루투스 구간: 정상이면 sco=16000B/s, bad=0, gap 은 수 ms, txfail=0 */
    ESP_LOGI(TAG, "sco stats: sco=%uB/s frames=%u bad=%u gap_max=%ums txfail=%u",
             (unsigned)(ms ? (uint64_t)sco.rx_bytes * 1000 / ms : 0), (unsigned)sco.rx_frames, (unsigned)sco.rx_bad,
             (unsigned)sco.max_gap_ms, (unsigned)sco.tx_fail);
    last_rx = st.rx_bytes;
    last_tick = now;
}

/* TICK_MS 마다 */
static void tick(void)
{
    static TickType_t last_stats;
    check_ai_audio();
    check_setup_end();
    if (s_ai_live && xTaskGetTickCount() - last_stats >= pdMS_TO_TICKS(STATS_LOG_MS)) {
        last_stats = xTaskGetTickCount();
        log_call_stats();
    }
}

static void dispatch(const agent_msg_t *m)
{
    switch (m->kind) {
    case MSG_PHONE:
        handle_phone(m);
        break;
    case MSG_LINK_UP:
        send_hello();
        break;
    case MSG_LINK_DOWN:
        on_link_lost();
        break;
    case MSG_COMMAND:
        handle_command(m);
        break;
    }
}

static void agent_task(void *arg)
{
    agent_msg_t m;
    for (;;) {
        bool got = xQueueReceive(s_queue, &m, pdMS_TO_TICKS(TICK_MS)) == pdTRUE;
        tick();
        if (got) {
            dispatch(&m);
        }
    }
}

void agent_start(void)
{
    s_queue = xQueueCreate(32, sizeof(agent_msg_t));

    const phone_callbacks_t phone_cb = {
        .on_event = on_phone_event,
        .on_rx_audio = on_phone_rx_audio,
        .fill_tx_audio = fill_phone_tx_audio,
    };
    phone_start(&phone_cb, DEVICE_NAME);
    log_heap("after bluetooth");

    xTaskCreate(agent_task, "agent", 4096, NULL, 4, NULL);
}

void agent_connect(const settings_t *settings)
{
    if (settings->server[0] == '\0' || settings->key[0] == '\0') {
        ESP_LOGW(TAG, "서버 주소·접속 키가 없습니다 — 설치 페이지에서 입력하세요");
        return;
    }
    const server_link_callbacks_t link_cb = {
        .on_connected = on_link_up,
        .on_disconnected = on_link_down,
        .on_command = on_command,
    };
    esp_err_t err = server_link_start(settings->server, settings->key, &link_cb);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "서버 연결을 시작하지 못했습니다: %s", esp_err_to_name(err));
    }
    log_heap("after server link");
}
