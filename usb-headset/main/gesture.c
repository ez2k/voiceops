#include "gesture.h"

enum {
    IDLE,
    FIRST_DOWN,
    FIRST_HOLD,
    WAIT_SECOND,
    SECOND_DOWN,
    SECOND_HOLD,
};

static const gesture_action_t NO_ACTION = { GESTURE_NONE, GESTURE_KEY_PLAY_PAUSE };

void gesture_init(gesture_t *g, uint32_t now_ms)
{
    *g = (gesture_t){ .raw = false, .raw_since = now_ms, .pressed = false, .state = IDLE, .since = now_ms };
}

static gesture_action_t act(gesture_t *g, int next, uint32_t now_ms, gesture_kind_t kind, gesture_key_t key)
{
    g->state = next;
    g->since = now_ms;
    return (gesture_action_t){ kind, key };
}

gesture_action_t gesture_feed(gesture_t *g, bool raw_pressed, uint32_t now_ms)
{
    if (raw_pressed != g->raw) {
        g->raw = raw_pressed;
        g->raw_since = now_ms;
    }
    bool pressed_edge = false, released_edge = false;
    if (g->raw != g->pressed && (uint32_t)(now_ms - g->raw_since) >= GESTURE_DEBOUNCE_MS) {
        g->pressed = g->raw;
        pressed_edge = g->pressed;
        released_edge = !g->pressed;
    }
    uint32_t elapsed = now_ms - g->since;

    switch (g->state) {
    case IDLE:
        if (pressed_edge) {
            return act(g, FIRST_DOWN, now_ms, GESTURE_NONE, GESTURE_KEY_PLAY_PAUSE);
        }
        break;
    case FIRST_DOWN:
        if (released_edge) {
            return act(g, WAIT_SECOND, now_ms, GESTURE_NONE, GESTURE_KEY_PLAY_PAUSE);
        }
        if (elapsed >= GESTURE_LONG_MS) {
            return act(g, FIRST_HOLD, now_ms, GESTURE_DOWN, GESTURE_KEY_PLAY_PAUSE);
        }
        break;
    case FIRST_HOLD:
        if (released_edge) {
            return act(g, IDLE, now_ms, GESTURE_UP, GESTURE_KEY_PLAY_PAUSE);
        }
        break;
    case WAIT_SECOND:
        if (pressed_edge) {
            return act(g, SECOND_DOWN, now_ms, GESTURE_NONE, GESTURE_KEY_FLASH);
        }
        if (elapsed >= GESTURE_DOUBLE_MS) {
            return act(g, IDLE, now_ms, GESTURE_TAP, GESTURE_KEY_PLAY_PAUSE);
        }
        break;
    case SECOND_DOWN:
        if (released_edge) {
            return act(g, IDLE, now_ms, GESTURE_TAP, GESTURE_KEY_FLASH);
        }
        if (elapsed >= GESTURE_LONG_MS) {
            return act(g, SECOND_HOLD, now_ms, GESTURE_DOWN, GESTURE_KEY_FLASH);
        }
        break;
    case SECOND_HOLD:
        if (released_edge) {
            return act(g, IDLE, now_ms, GESTURE_UP, GESTURE_KEY_FLASH);
        }
        break;
    }
    return NO_ACTION;
}
