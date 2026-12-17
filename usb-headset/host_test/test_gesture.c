/* gesture.c 를 PC 에서 시험한다: 10ms 마다 버튼 상태를 넣고 나온 동작을 확인. */
#include <stdio.h>
#include <stdlib.h>

#include "gesture.h"

static int failures;

#define CHECK(cond, msg)                                         \
    do {                                                         \
        if (!(cond)) {                                           \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg);  \
            failures++;                                          \
        }                                                        \
    } while (0)

typedef struct {
    gesture_action_t a;
    uint32_t at;
} event_t;

/* script: 시각(ms)별 버튼 상태 구간. 마지막 구간 뒤로는 떼어 둔 채 2초 더 돌린다. */
typedef struct {
    uint32_t until;
    int pressed;
} span_t;

static int run(const span_t *script, int n, event_t *out, int max)
{
    gesture_t g;
    gesture_init(&g, 0);
    int count = 0, s = 0;
    uint32_t end = script[n - 1].until + 2000;
    for (uint32_t t = 10; t <= end; t += 10) {
        while (s < n && t >= script[s].until) {
            s++;
        }
        bool pressed = s < n && script[s].pressed;
        gesture_action_t a = gesture_feed(&g, pressed, t);
        if (a.kind != GESTURE_NONE && count < max) {
            out[count++] = (event_t){ a, t };
        }
    }
    return count;
}

static void single_click(void)
{
    const span_t s[] = { { 100, 0 }, { 250, 1 } };   /* 100~250ms 누름 */
    event_t e[4];
    int n = run(s, 2, e, 4);
    CHECK(n == 1, "single click → one action");
    CHECK(e[0].a.kind == GESTURE_TAP && e[0].a.key == GESTURE_KEY_PLAY_PAUSE, "single click → Play/Pause tap");
    CHECK(e[0].at >= 250 + GESTURE_DOUBLE_MS, "waits for a possible second click");
    CHECK(e[0].at <= 250 + GESTURE_DEBOUNCE_MS + GESTURE_DOUBLE_MS + 20, "not much later than that");
}

static void double_click(void)
{
    const span_t s[] = { { 100, 0 }, { 220, 1 }, { 400, 0 }, { 520, 1 } };
    event_t e[4];
    int n = run(s, 4, e, 4);
    CHECK(n == 1, "double click → one action");
    CHECK(e[0].a.kind == GESTURE_TAP && e[0].a.key == GESTURE_KEY_FLASH, "double click → Flash tap");
    CHECK(e[0].at < 520 + 100, "sent right after the second release");
}

static void long_press(void)
{
    const span_t s[] = { { 100, 0 }, { 2100, 1 } };   /* 2초 누름 */
    event_t e[4];
    int n = run(s, 2, e, 4);
    CHECK(n == 2, "long press → down and up");
    CHECK(e[0].a.kind == GESTURE_DOWN && e[0].a.key == GESTURE_KEY_PLAY_PAUSE, "Play/Pause down");
    CHECK(e[0].at >= 100 + GESTURE_LONG_MS && e[0].at < 100 + GESTURE_LONG_MS + 100, "down after the long-press time");
    CHECK(e[1].a.kind == GESTURE_UP && e[1].a.key == GESTURE_KEY_PLAY_PAUSE, "Play/Pause up");
    CHECK(e[1].at >= 2100 && e[1].at < 2100 + 100, "up when released");
}

static void double_then_hold(void)
{
    const span_t s[] = { { 100, 0 }, { 200, 1 }, { 350, 0 }, { 1600, 1 } };
    event_t e[4];
    int n = run(s, 4, e, 4);
    CHECK(n == 2, "second press held → down and up");
    CHECK(e[0].a.kind == GESTURE_DOWN && e[0].a.key == GESTURE_KEY_FLASH, "Flash down");
    CHECK(e[1].a.kind == GESTURE_UP && e[1].a.key == GESTURE_KEY_FLASH, "Flash up");
}

static void bouncy_press(void)
{
    /* 누를 때 접점이 10ms 간격으로 튄다 → 한 번 누름 */
    const span_t s[] = { { 100, 0 }, { 110, 1 }, { 120, 0 }, { 130, 1 }, { 140, 0 }, { 300, 1 },
                         { 310, 0 }, { 320, 1 } };
    event_t e[4];
    int n = run(s, 8, e, 4);
    CHECK(n == 1, "bounces are one press");
    CHECK(e[0].a.kind == GESTURE_TAP && e[0].a.key == GESTURE_KEY_PLAY_PAUSE, "bouncy click → Play/Pause tap");
}

static void glitch(void)
{
    const span_t s[] = { { 100, 0 }, { 120, 1 } };   /* 20ms 짜리 잡음 */
    event_t e[4];
    int n = run(s, 2, e, 4);
    CHECK(n == 0, "a glitch shorter than the debounce time does nothing");
}

static void wraparound(void)
{
    /* esp_timer 밀리초가 32비트를 넘어 0 으로 돌아도 같다 */
    gesture_t g;
    uint32_t t0 = UINT32_MAX - 300;
    gesture_init(&g, t0);
    int taps = 0;
    for (uint32_t i = 1; i <= 200; i++) {
        uint32_t t = t0 + i * 10;   /* 일부러 넘친다 */
        bool pressed = i >= 10 && i < 25;
        gesture_action_t a = gesture_feed(&g, pressed, t);
        if (a.kind == GESTURE_TAP && a.key == GESTURE_KEY_PLAY_PAUSE) {
            taps++;
        }
        CHECK(a.kind != GESTURE_DOWN, "no long press across wraparound");
    }
    CHECK(taps == 1, "click across wraparound");
}

int main(void)
{
    single_click();
    double_click();
    long_press();
    double_then_hold();
    bouncy_press();
    glitch();
    wraparound();
    if (failures) {
        printf("gesture: %d failure(s)\n", failures);
        return EXIT_FAILURE;
    }
    printf("gesture: all passed\n");
    return EXIT_SUCCESS;
}
