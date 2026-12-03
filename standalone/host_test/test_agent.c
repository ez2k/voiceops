/*
 * 통화 흐름 (agent.c) 을 가짜 폰·가짜 서버 연결로 PC 에서 시험한다.
 * agent.c 를 그대로 포함해 안쪽 함수(dispatch, tick)를 직접 부른다. 폰 이벤트 순서는 HFP 규격의 +CIEV 순서를 따른다.
 *   ./run.sh
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "../main/agent.c"

static int s_failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); s_failures++; } } while (0)

/* ---- 가짜 ESP-IDF·FreeRTOS ---- */

static TickType_t s_now = 1000;
TickType_t xTaskGetTickCount(void) { return s_now; }
void vTaskDelay(TickType_t t) { s_now += t; }
BaseType_t xTaskCreate(void (*fn)(void *), const char *n, uint32_t st, void *a, int p, void *h)
{
    (void)fn; (void)n; (void)st; (void)a; (void)p; (void)h;
    return pdPASS;
}
QueueHandle_t xQueueCreate(size_t length, size_t item_size) { (void)length; (void)item_size; return (QueueHandle_t)1; }
static agent_msg_t s_posted[16];
static int s_posted_n;
BaseType_t xQueueSend(QueueHandle_t q, const void *item, TickType_t w)
{
    (void)q; (void)w;
    memcpy(&s_posted[s_posted_n++], item, sizeof(agent_msg_t));
    return pdTRUE;
}
BaseType_t xQueueReceive(QueueHandle_t q, void *item, TickType_t w) { (void)q; (void)item; (void)w; return 0; }
const char *esp_err_to_name(esp_err_t code) { return code == ESP_OK ? "ESP_OK" : "ESP_ERR"; }
const esp_app_desc_t *esp_app_get_description(void)
{
    static const esp_app_desc_t d = {.version = "b9-test"};
    return &d;
}
uint32_t esp_get_free_heap_size(void) { return 100000; }
uint32_t esp_get_minimum_free_heap_size(void) { return 90000; }
size_t heap_caps_get_largest_free_block(uint32_t caps) { (void)caps; return 30000; }
int wifi_rssi(void) { return -50; }

/* ---- 가짜 폰 (한 일을 순서대로 적어 둔다) ---- */

static char s_phone_log[512];
static esp_err_t s_phone_result = ESP_OK;
static void did(const char *fmt, ...)
{
    char one[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(one, sizeof(one), fmt, ap);
    va_end(ap);
    strncat(s_phone_log, one, sizeof(s_phone_log) - strlen(s_phone_log) - 2);
    strcat(s_phone_log, ";");
}
void phone_start(const phone_callbacks_t *cb, const char *name) { (void)cb; (void)name; }
esp_err_t phone_answer(void) { did("answer"); return s_phone_result; }
esp_err_t phone_hangup(void) { did("hangup"); return ESP_OK; }
esp_err_t phone_dial(const char *number) { did("dial %s", number); return s_phone_result; }
esp_err_t phone_dtmf(const char *digits) { did("dtmf %s", digits); return ESP_OK; }
esp_err_t phone_audio_connect(void) { did("audio_connect"); return ESP_OK; }
esp_err_t phone_audio_disconnect(void) { did("audio_disconnect"); return ESP_OK; }
void phone_get_audio_stats(phone_audio_stats_t *st, bool reset) { (void)reset; memset(st, 0, sizeof(*st)); }
const char *phone_conn_state_name(int state) { return state == 4 ? "slc" : "disconnected"; }

/* ---- 가짜 서버 연결 ---- */

static char s_sent[32][160];
static int s_sent_n;
static bool s_link_audio;
void server_link_send(const char *json) { snprintf(s_sent[s_sent_n++ % 32], sizeof(s_sent[0]), "%s", json); }
void server_link_audio_start(void) { s_link_audio = true; }
void server_link_audio_stop(void) { s_link_audio = false; }
void server_link_push_caller_audio(const uint8_t *pcm, size_t len) { (void)pcm; (void)len; }
size_t server_link_pull_ai_audio(uint8_t *pcm, size_t len) { (void)pcm; (void)len; return 0; }
size_t server_link_pending_ai_audio(void) { return 0; }
void server_link_get_stats(link_stats_t *st) { memset(st, 0, sizeof(*st)); }
esp_err_t server_link_start(const char *server, const char *key, const server_link_callbacks_t *cb)
{
    (void)server; (void)key; (void)cb;
    return ESP_OK;
}
bool server_link_connected(void) { return true; }

/* ---- 도우미 ---- */

static void phone(phone_event_type_t evt, int value, const char *text)
{
    agent_msg_t m = {.kind = MSG_PHONE, .evt = evt, .value = value};
    snprintf(m.text, sizeof(m.text), "%s", text ? text : "");
    dispatch(&m);
}

static void command(link_cmd_t cmd, const char *arg)
{
    agent_msg_t m = {.kind = MSG_COMMAND, .evt = cmd};
    snprintf(m.text, sizeof(m.text), "%s", arg ? arg : "");
    dispatch(&m);
}

static void wait_ms(int ms)
{
    for (int t = 0; t < ms; t += TICK_MS) {
        s_now += pdMS_TO_TICKS(TICK_MS);
        tick();
    }
}

static void clear_log(void)
{
    s_phone_log[0] = '\0';
    s_sent_n = 0;
}

/* 서버로 보낸 것들을 한 줄로 (순서 확인용) */
static const char *sent(void)
{
    static char all[2048];
    all[0] = '\0';
    for (int i = 0; i < s_sent_n && i < 32; i++) {
        strcat(all, s_sent[i]);
        strcat(all, "\n");
    }
    return all;
}

#define RINGING(num) "{\"type\":\"call\",\"state\":\"ringing\",\"number\":\"" num "\"}\n"
#define ACTIVE_AI    "{\"type\":\"call\",\"state\":\"active\",\"ai\":true}\n"
#define ACTIVE_HUMAN "{\"type\":\"call\",\"state\":\"active\",\"ai\":false}\n"
#define DIALING_AI   "{\"type\":\"call\",\"state\":\"dialing\",\"ai\":true}\n"
#define ENDED        "{\"type\":\"call\",\"state\":\"ended\"}\n"

/* ---- 시험 ---- */

static void test_hello(void)
{
    clear_log();
    phone(PHONE_EVT_CONN, 4, "aa:bb");
    agent_msg_t up = {.kind = MSG_LINK_UP};
    dispatch(&up);
    CHECK(strcmp(sent(), "{\"type\":\"phone\",\"state\":\"slc\"}\n"
                         "{\"type\":\"hello\",\"version\":\"b9-test\",\"phone\":\"slc\"}\n") == 0);
}

static void test_incoming_ai(void)
{
    clear_log();
    phone(PHONE_EVT_CALLSETUP, 1, NULL);
    phone(PHONE_EVT_AUDIO_ON, 8000, NULL);           /* 벨소리(in-band) 때문에 먼저 열림 */
    phone(PHONE_EVT_CLIP, 0, "010-1234-5678");
    phone(PHONE_EVT_RING, 0, NULL);
    phone(PHONE_EVT_CLIP, 0, "01012345678");         /* 같은 번호는 다시 알리지 않는다 */
    CHECK(strcmp(sent(), RINGING("") RINGING("01012345678")) == 0);
    CHECK(strcmp(s_phone_log, "") == 0);             /* 서버가 정하기 전에는 받지 않는다 */

    command(LINK_CMD_ANSWER, NULL);
    phone(PHONE_EVT_CALL, 1, NULL);
    phone(PHONE_EVT_CALLSETUP, 0, NULL);
    CHECK(strcmp(s_phone_log, "answer;") == 0);
    CHECK(strcmp(sent(), RINGING("") RINGING("01012345678") ACTIVE_AI) == 0);
    CHECK(s_link_audio && s_ai_live);

    /* 받는 순간 폰이 음성 채널을 닫았다 다시 연다 → 이어 간다 (서버에 다시 알리지 않는다) */
    phone(PHONE_EVT_AUDIO_OFF, 0, NULL);
    CHECK(!s_ai_live);
    wait_ms(1000);
    phone(PHONE_EVT_AUDIO_ON, 8000, NULL);
    CHECK(s_ai_live && s_sent_n == 3);
    wait_ms(5000);
    CHECK(s_sent_n == 3);

    command(LINK_CMD_DTMF, "1");
    command(LINK_CMD_HANGUP, NULL);
    phone(PHONE_EVT_CALL, 0, NULL);
    phone(PHONE_EVT_AUDIO_OFF, 0, NULL);
    CHECK(strcmp(s_phone_log, "answer;dtmf 1;hangup;") == 0);
    CHECK(strstr(sent(), ACTIVE_AI ENDED) != NULL && s_sent_n == 4);
    CHECK(!s_link_audio && !s_ai_live && !in_call());
}

static void test_human_answers(void)
{
    clear_log();
    phone(PHONE_EVT_CALLSETUP, 1, NULL);
    phone(PHONE_EVT_CLIP, 0, "0212345678");
    phone(PHONE_EVT_AUDIO_ON, 8000, NULL);
    phone(PHONE_EVT_CALL, 1, NULL);                  /* 서버가 받으라고 하기 전에 폰에서 받았다 */
    phone(PHONE_EVT_CALLSETUP, 0, NULL);
    command(LINK_CMD_ANSWER, NULL);                  /* 늦게 온 받기 명령은 무시 */
    CHECK(strcmp(s_phone_log, "audio_disconnect;") == 0);
    CHECK(strcmp(sent(), RINGING("") RINGING("0212345678") ACTIVE_HUMAN) == 0);
    CHECK(!s_link_audio);
    phone(PHONE_EVT_AUDIO_OFF, 0, NULL);
    phone(PHONE_EVT_CALL, 0, NULL);
    CHECK(strstr(sent(), ENDED) != NULL);
}

static void test_missed(void)
{
    clear_log();
    phone(PHONE_EVT_CALLSETUP, 1, NULL);
    phone(PHONE_EVT_CALLSETUP, 0, NULL);             /* 상대가 끊었다 (통화 연결 없음) */
    wait_ms(1000);
    CHECK(strcmp(sent(), RINGING("")) == 0);
    wait_ms(1000);
    CHECK(strcmp(sent(), RINGING("") ENDED) == 0);
    CHECK(!in_call());
}

static void test_ai_dial(void)
{
    clear_log();
    command(LINK_CMD_DIAL, "021234567");
    phone(PHONE_EVT_CALLSETUP, 2, NULL);
    phone(PHONE_EVT_AUDIO_ON, 8000, NULL);           /* 신호음 — 받을 때까지 AI 는 기다린다 */
    phone(PHONE_EVT_CALLSETUP, 3, NULL);
    CHECK(strcmp(sent(), DIALING_AI) == 0 && !s_link_audio);
    phone(PHONE_EVT_CALL, 1, NULL);                  /* 상대가 받았다 */
    phone(PHONE_EVT_CALLSETUP, 0, NULL);
    CHECK(strcmp(sent(), DIALING_AI ACTIVE_AI) == 0 && s_link_audio);

    command(LINK_CMD_TRANSFER, NULL);                /* 사람에게: 소리를 폰 본체로 */
    phone(PHONE_EVT_AUDIO_OFF, 0, NULL);
    CHECK(strcmp(s_phone_log, "dial 021234567;audio_disconnect;") == 0);
    CHECK(strcmp(sent(), DIALING_AI ACTIVE_AI ACTIVE_HUMAN) == 0 && !s_link_audio);
    wait_ms(5000);
    CHECK(s_sent_n == 3 && strcmp(s_phone_log, "dial 021234567;audio_disconnect;") == 0);  /* 다시 가져오지 않는다 */
    phone(PHONE_EVT_CALL, 0, NULL);
    CHECK(strstr(sent(), ENDED) != NULL);
}

static void test_ai_dial_no_answer_and_errors(void)
{
    clear_log();
    command(LINK_CMD_DIAL, "021234567");
    phone(PHONE_EVT_CALLSETUP, 2, NULL);
    phone(PHONE_EVT_CALLSETUP, 3, NULL);
    phone(PHONE_EVT_CALLSETUP, 0, NULL);             /* 안 받음·통화 중 */
    wait_ms(2000);
    CHECK(strcmp(sent(), DIALING_AI ENDED) == 0);

    /* 통화 중에는 걸지 않는다 */
    clear_log();
    phone(PHONE_EVT_CALLSETUP, 1, NULL);
    command(LINK_CMD_DIAL, "021234567");
    CHECK(strstr(sent(), "{\"type\":\"error\",\"message\":\"통화 중입니다\"}") != NULL);
    CHECK(strcmp(s_phone_log, "") == 0);
    phone(PHONE_EVT_CALLSETUP, 0, NULL);
    wait_ms(2000);

    /* 폰이 걸기를 거절 (블루투스 끊김 등) */
    clear_log();
    s_phone_result = ESP_FAIL;
    command(LINK_CMD_DIAL, "021234567");
    s_phone_result = ESP_OK;
    CHECK(strcmp(sent(), "{\"type\":\"error\",\"message\":\"폰이 전화를 걸지 못했습니다\"}\n") == 0);
    CHECK(!in_call());
}

static void test_human_dial(void)
{
    clear_log();
    phone(PHONE_EVT_CALLSETUP, 2, NULL);             /* 사람이 폰에서 건다 */
    phone(PHONE_EVT_AUDIO_ON, 8000, NULL);
    phone(PHONE_EVT_AUDIO_OFF, 0, NULL);             /* 소리를 폰 본체로 돌렸다 */
    phone(PHONE_EVT_CALLSETUP, 3, NULL);
    phone(PHONE_EVT_CALL, 1, NULL);
    phone(PHONE_EVT_CALL, 0, NULL);
    CHECK(strcmp(s_phone_log, "audio_disconnect;") == 0);
    CHECK(strcmp(sent(), "{\"type\":\"call\",\"state\":\"dialing\",\"ai\":false}\n" ACTIVE_HUMAN ENDED) == 0);
}

static void test_takeover_and_no_audio(void)
{
    /* AI 통화 중 사람이 폰에서 소리를 가져가 3초 넘게 안 돌아온다 → 사람 통화 */
    clear_log();
    phone(PHONE_EVT_CALLSETUP, 1, NULL);
    command(LINK_CMD_ANSWER, NULL);
    phone(PHONE_EVT_CALL, 1, NULL);
    phone(PHONE_EVT_AUDIO_ON, 8000, NULL);
    phone(PHONE_EVT_CALLSETUP, 0, NULL);
    phone(PHONE_EVT_AUDIO_OFF, 0, NULL);
    wait_ms(2000);
    CHECK(strcmp(sent(), RINGING("") ACTIVE_AI) == 0);
    wait_ms(2000);
    CHECK(strcmp(sent(), RINGING("") ACTIVE_AI ACTIVE_HUMAN) == 0 && !s_link_audio);
    CHECK(strcmp(s_phone_log, "answer;") == 0);      /* 소리를 다시 가져오지 않는다 */
    phone(PHONE_EVT_CALL, 0, NULL);

    /* AI 가 받았는데 폰이 음성 채널을 안 연다 → 2초 뒤 직접 열고, 15초가 지나면 사람에게 */
    clear_log();
    phone(PHONE_EVT_CALLSETUP, 1, NULL);
    command(LINK_CMD_ANSWER, NULL);
    phone(PHONE_EVT_CALL, 1, NULL);
    wait_ms(2200);
    CHECK(strcmp(s_phone_log, "answer;audio_connect;") == 0);
    wait_ms(13000);
    CHECK(strcmp(sent(), RINGING("") ACTIVE_HUMAN) == 0);
    phone(PHONE_EVT_CALL, 0, NULL);
}

static void test_link_lost(void)
{
    agent_msg_t down = {.kind = MSG_LINK_DOWN};

    /* AI 통화 중 서버가 끊김 → 사람에게 */
    clear_log();
    phone(PHONE_EVT_CALLSETUP, 1, NULL);
    command(LINK_CMD_ANSWER, NULL);
    phone(PHONE_EVT_CALL, 1, NULL);
    phone(PHONE_EVT_AUDIO_ON, 8000, NULL);
    dispatch(&down);
    CHECK(strcmp(s_phone_log, "answer;audio_disconnect;") == 0 && !s_link_audio && !s_ai);
    phone(PHONE_EVT_CALL, 0, NULL);

    /* AI 가 걸던 중 서버가 끊김 → 끊는다 */
    clear_log();
    command(LINK_CMD_DIAL, "021234567");
    phone(PHONE_EVT_CALLSETUP, 2, NULL);
    dispatch(&down);
    CHECK(strcmp(s_phone_log, "dial 021234567;hangup;") == 0);
    phone(PHONE_EVT_CALLSETUP, 0, NULL);
    wait_ms(2000);
    CHECK(!in_call());
}

int main(void)
{
    agent_start();
    test_hello();
    test_incoming_ai();
    test_human_answers();
    test_missed();
    test_ai_dial();
    test_ai_dial_no_answer_and_errors();
    test_human_dial();
    test_takeover_and_no_audio();
    test_link_lost();
    if (s_failures) {
        printf("%d FAILED\n", s_failures);
        return 1;
    }
    printf("agent tests passed\n");
    return 0;
}
