/* BOOT 버튼 누름 패턴 → 헤드셋 버튼 동작. 하드웨어와 무관한 순수 로직 (host_test 에서 시험).
 *
 *   1번 짧게        → Play/Pause 짧게   (안드로이드식: 울릴 때 받기, 통화 중 끊기)
 *   1번 길게(0.8초) → Play/Pause 누른 채 (뗄 때 놓음. 안드로이드식 길게 누르기)
 *   2번 짧게        → Flash 짧게        (아이폰식 헤드셋 버튼)
 *   2번째를 길게    → Flash 누른 채
 *
 * 1번 짧게는 두 번째 누름을 기다려야 하므로 손을 뗀 뒤 0.4초 늦게 나간다. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define GESTURE_DEBOUNCE_MS  30
#define GESTURE_DOUBLE_MS    400
#define GESTURE_LONG_MS      800

typedef enum {
    GESTURE_NONE,
    GESTURE_TAP,    /* 눌렀다 뗌 */
    GESTURE_DOWN,   /* 누르기 시작 (뗄 때 GESTURE_UP) */
    GESTURE_UP,
} gesture_kind_t;

typedef enum {
    GESTURE_KEY_PLAY_PAUSE,
    GESTURE_KEY_FLASH,
} gesture_key_t;

typedef struct {
    gesture_kind_t kind;
    gesture_key_t key;
} gesture_action_t;

typedef struct {
    bool raw;
    uint32_t raw_since;
    bool pressed;        /* 떨림을 걸러낸 상태 */
    int state;
    uint32_t since;
} gesture_t;

void gesture_init(gesture_t *g, uint32_t now_ms);
/* 버튼 상태를 주기적으로(약 10ms) 넣는다. 할 동작이 생기면 kind != GESTURE_NONE */
gesture_action_t gesture_feed(gesture_t *g, bool raw_pressed, uint32_t now_ms);
