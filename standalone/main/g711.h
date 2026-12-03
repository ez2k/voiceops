/* G.711 μ-law (전화 음성 8비트 압축). 서버와 주고받는 통화 음성이 이 형식이다. */
#pragma once

#include <stdint.h>

uint8_t g711_ulaw_encode(int16_t pcm);
int16_t g711_ulaw_decode(uint8_t ulaw);
