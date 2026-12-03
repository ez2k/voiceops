/*
 * 서버 상시 연결 (WebSocket) — 기기는 켜져 있는 동안 늘 서버에 붙어 있다.
 *
 *   글(JSON)    기기 → 서버: 폰·통화 이벤트       서버 → 기기: answer, dial, hangup, transfer, dtmf, clear, turn_end
 *   바이너리    기기 → 서버: 상대 음성             서버 → 기기: AI 음성      (둘 다 μ-law 8kHz, 전화망과 같은 1초 8KB)
 *
 * 메시지 모양은 서버 relay/geminirelay/device.py 머리말에 있다.
 * 끊기면 esp_websocket_client 가 스스로 다시 붙는다.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    LINK_CMD_ANSWER,
    LINK_CMD_DIAL,      /* arg = 번호 */
    LINK_CMD_HANGUP,
    LINK_CMD_TRANSFER,
    LINK_CMD_DTMF,      /* arg = 누를 키 */
} link_cmd_t;

typedef struct {
    /* 모두 WebSocket 태스크에서 불린다. 오래 막지 말고 큐로 넘길 것. */
    void (*on_connected)(void);
    void (*on_disconnected)(void);
    void (*on_command)(link_cmd_t cmd, const char *arg);
} server_link_callbacks_t;

/* server: 웹 페이지와 같은 서버 주소 (https://… → wss://…/v1/device, http://… → ws://…/v1/device)
 * key: 접속 키 (Authorization: Bearer). 문자열은 프로그램이 끝날 때까지 유효해야 한다. */
esp_err_t server_link_start(const char *server, const char *key, const server_link_callbacks_t *callbacks);

bool server_link_connected(void);

/* JSON 한 줄을 보낸다 (아무 태스크에서나). 연결이 없으면 버린다. */
void server_link_send(const char *json);

/* AI 통화 음성을 시작·멈춘다. 시작하면 상대 음성을 보내고, 받은 AI 음성을 폰으로 내보낸다. */
void server_link_audio_start(void);
void server_link_audio_stop(void);

/* 상대 음성 8kHz 16bit PCM (블루투스 태스크에서, 막지 않음) */
void server_link_push_caller_audio(const uint8_t *pcm, size_t len);

/* 폰으로 보낼 AI 음성을 8kHz 16bit PCM 으로 꺼낸다 (블루투스 태스크에서, 막지 않음) */
size_t server_link_pull_ai_audio(uint8_t *pcm, size_t len);

/* 아직 폰으로 나가지 않은 AI 음성 (바이트) */
size_t server_link_pending_ai_audio(void);

typedef struct {
    uint32_t rx_bytes;        /* 서버에서 받은 바이트 (AI 음성은 1초 8KB) */
    uint32_t underruns;       /* AI 가 말하는 도중 음성이 바닥난 횟수 (네트워크가 못 따라옴) */
    uint32_t send_fails;      /* 보내기 실패 횟수 */
    uint32_t ai_buffered_ms;  /* 아직 폰으로 안 나간 AI 음성 */
    uint32_t prebuffer_ms;    /* 지터 버퍼 문턱 (끊길 때마다 늘어난다) */
} link_stats_t;

void server_link_get_stats(link_stats_t *stats);
