/*
 * G.711 μ-law (g711.c) 를 PC 에서 시험한다.
 *   ./run.sh
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "g711.h"

static int s_failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); s_failures++; } } while (0)

/* ---- G.711 μ-law ---- */

static void test_g711(void)
{
    CHECK(g711_ulaw_encode(0) == 0xFF);
    CHECK(g711_ulaw_decode(0xFF) == 0);
    CHECK(g711_ulaw_decode(0x80) == 32124);
    CHECK(g711_ulaw_decode(0x00) == -32124);
    CHECK(g711_ulaw_encode(32767) == 0x80);
    CHECK(g711_ulaw_encode(-32768) == 0x00);

    /* 왕복: 오차는 값 크기에 비례(로그 압축) — 작은 소리는 정밀, 큰 소리는 3% 안 */
    for (int v = -32768; v <= 32767; v += 7) {
        int back = g711_ulaw_decode(g711_ulaw_encode((int16_t)v));
        int err = abs(back - v);
        CHECK(err <= 4 + abs(v) / 32 || abs(v) > 32124);
        if (s_failures > 10) {
            break;
        }
    }
    /* 256개 코드 모두 디코드 → 다시 인코드하면 같은 코드 (0x7F 와 0xFF 는 둘 다 0 이라 0xFF 로) */
    for (int u = 0; u < 256; u++) {
        uint8_t again = g711_ulaw_encode(g711_ulaw_decode((uint8_t)u));
        CHECK(again == u || (u == 0x7F && again == 0xFF));
    }
}

int main(void)
{
    test_g711();
    if (s_failures) {
        printf("%d FAILED\n", s_failures);
        return 1;
    }
    printf("g711 tests passed\n");
    return 0;
}
