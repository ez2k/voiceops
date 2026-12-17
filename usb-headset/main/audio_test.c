#include "audio_test.h"

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "sdkconfig.h"

#define RATE           CONFIG_UAC_SAMPLE_RATE
#define SPK_CH         CONFIG_UAC_SPEAKER_CHANNEL_NUM
#define BYTES_PER_MS   (RATE / 1000 * 2)           /* 모노 16비트 */

#define ECHO_DELAY_MS  1000   /* 통화 상대 목소리를 이만큼 늦게 되돌린다 (폰의 반향 제거가 지우지 못할 만큼) */
#define ECHO_SLACK_MS  200    /* 이보다 더 쌓이면 오래된 것을 버려 지연을 1초 근처로 */
#define ECHO_CAP_MS    1500
#define BEEP_EVERY_MS  2000
#define BEEP_MS        150
#define BEEP_HZ        1000
#define BEEP_AMP       6000   /* 약 -15 dBFS */
#define SINE_LEN       (RATE / BEEP_HZ)

_Static_assert(CONFIG_UAC_MIC_CHANNEL_NUM == 1, "mic is mono");
_Static_assert(CONFIG_UAC_BYTES_PER_SAMPLE == 2, "16-bit samples");
_Static_assert(RATE % BEEP_HZ == 0, "whole beep period");

static StreamBufferHandle_t s_echo;
static int16_t s_sine[SINE_LEN];
static bool s_primed;        /* 마이크 쪽만 쓴다: 1초가 모였는지 */
static uint32_t s_mic_pos;   /* 마이크 쪽만 쓴다: 보낸 샘플 수 */

static atomic_uint s_speaker_bytes;
static atomic_int s_speaker_peak;
static atomic_uint s_mic_bytes;

esp_err_t audio_test_init(void)
{
    s_echo = xStreamBufferCreate(ECHO_CAP_MS * BYTES_PER_MS, 1);
    if (s_echo == NULL) {
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0; i < SINE_LEN; i++) {
        s_sine[i] = (int16_t)lroundf(BEEP_AMP * sinf(2.0f * (float)M_PI * (float)i / SINE_LEN));
    }
    return ESP_OK;
}

esp_err_t audio_test_on_speaker(uint8_t *buf, size_t len, void *ctx)
{
    (void)ctx;
    const int16_t *in = (const int16_t *)buf;
    size_t frames = len / (2 * SPK_CH);
    int16_t mono[192];
    int peak = 0;
    for (size_t i = 0; i < frames;) {
        size_t n = 0;
        for (; n < sizeof(mono) / sizeof(mono[0]) && i < frames; n++, i++) {
            int32_t s = 0;
            for (int c = 0; c < SPK_CH; c++) {
                s += in[i * SPK_CH + c];
            }
            s /= SPK_CH;
            mono[n] = (int16_t)s;
            int a = s < 0 ? -s : s;
            if (a > peak) {
                peak = a;
            }
        }
        xStreamBufferSend(s_echo, mono, n * sizeof(mono[0]), 0);   /* 가득 차면 버린다 */
    }
    atomic_fetch_add(&s_speaker_bytes, (unsigned)len);
    int old = atomic_load(&s_speaker_peak);
    while (peak > old && !atomic_compare_exchange_weak(&s_speaker_peak, &old, peak)) {
    }
    return ESP_OK;
}

esp_err_t audio_test_on_mic(uint8_t *buf, size_t len, size_t *bytes_read, void *ctx)
{
    (void)ctx;
    const size_t delay = ECHO_DELAY_MS * BYTES_PER_MS;
    size_t have = xStreamBufferBytesAvailable(s_echo);
    if (!s_primed && have >= delay) {
        s_primed = true;
    }
    size_t got = 0;
    if (s_primed) {
        while (have > delay + ECHO_SLACK_MS * BYTES_PER_MS) {
            uint8_t drop[256];
            size_t n = have - delay < sizeof(drop) ? have - delay : sizeof(drop);
            have -= xStreamBufferReceive(s_echo, drop, n, 0);
        }
        got = xStreamBufferReceive(s_echo, buf, len, 0);
        if (got < len) {
            s_primed = false;   /* 들어오던 소리가 끊겼다 → 다시 1초를 모은다 */
        }
    }
    memset(buf + got, 0, len - got);

    int16_t *out = (int16_t *)buf;
    const uint32_t period = BEEP_EVERY_MS * (RATE / 1000);
    const uint32_t beep = BEEP_MS * (RATE / 1000);
    for (size_t i = 0; i < len / 2; i++, s_mic_pos++) {
        uint32_t t = s_mic_pos % period;
        if (t < beep) {
            int32_t v = out[i] + s_sine[t % SINE_LEN];
            out[i] = (int16_t)(v > INT16_MAX ? INT16_MAX : v < INT16_MIN ? INT16_MIN : v);
        }
    }
    *bytes_read = len;
    atomic_fetch_add(&s_mic_bytes, (unsigned)len);
    return ESP_OK;
}

void audio_test_take_stats(audio_test_stats_t *out)
{
    out->speaker_bytes = atomic_exchange(&s_speaker_bytes, 0);
    out->speaker_peak = atomic_exchange(&s_speaker_peak, 0);
    out->mic_bytes = atomic_exchange(&s_mic_bytes, 0);
    out->echo_ms = xStreamBufferBytesAvailable(s_echo) / BYTES_PER_MS;
}
