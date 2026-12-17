/* 통화 소리 시험 신호: 폰이 헤드셋으로 보낸 소리(통화 상대 목소리)를 1초 뒤 마이크로 되돌려 보내고,
 * 2초마다 짧은 '삐' 소리를 섞는다. 통화 상대는
 *   - '삐' 가 들리면: 헤드셋 → 폰 (마이크) 경로가 된다
 *   - 1초 뒤 자기 목소리가 들리면: 폰 → 헤드셋 (스피커) 경로도 된다 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint32_t speaker_bytes;   /* 지난 측정 이후 폰 → 헤드셋 바이트 */
    int32_t speaker_peak;     /* 그 사이 가장 큰 소리 (0..32768) */
    uint32_t mic_bytes;       /* 헤드셋 → 폰 바이트 */
    uint32_t echo_ms;         /* 지금 쌓여 있는 되돌림 소리 길이 */
} audio_test_stats_t;

esp_err_t audio_test_init(void);

/* usb_device_uac 콜백 */
esp_err_t audio_test_on_speaker(uint8_t *buf, size_t len, void *ctx);
esp_err_t audio_test_on_mic(uint8_t *buf, size_t len, size_t *bytes_read, void *ctx);

/* 측정값을 읽고 0 으로 되돌린다 */
void audio_test_take_stats(audio_test_stats_t *out);
