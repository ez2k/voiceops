/* USB 헤드셋 실험 펌웨어 (ESP32-S3).
 *
 * 폰에 USB 헤드셋(USB Audio Class 2.0, 단자 종류 Headset)으로 붙어서 확인한다:
 *   1) 폰이 통화 소리를 USB 로 보내고 받는지 — audio_test.c (1초 메아리 + 2초마다 삐)
 *   2) 헤드셋 버튼으로 전화를 받고 끊을 수 있는지 — headset_button.c (BOOT 버튼)
 * 무슨 일이 일어나는지는 UART 로그(보드의 UART/COM 포트, 115200)로 본다. */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tusb.h"
#include "usb_device_uac.h"

#include "audio_test.h"
#include "headset_button.h"
#include "usb_descriptors.h"

static const char *TAG = "headset";

void tud_mount_cb(void)
{
    ESP_LOGI(TAG, "폰이 헤드셋으로 인식했습니다 (USB 연결)");
}

void tud_umount_cb(void)
{
    ESP_LOGI(TAG, "USB 연결이 끊겼습니다");
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
    ESP_LOGI(TAG, "폰이 USB 를 절전시켰습니다");
}

void tud_resume_cb(void)
{
    ESP_LOGI(TAG, "폰이 USB 를 깨웠습니다");
}

static void on_volume(uint32_t volume, void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "폰이 헤드셋 볼륨을 %u 로 (0~100)", (unsigned)volume);
}

static void on_mute(uint32_t mute, void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "폰이 헤드셋 소리를 %s", mute ? "껐습니다 (음소거)" : "켰습니다");
}

static void report_loop(void)
{
    bool speaker_on = false, mic_on = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        audio_test_stats_t s;
        audio_test_take_stats(&s);

        bool sp = s.speaker_bytes > 0, mc = s.mic_bytes > 0;
        if (sp != speaker_on) {
            ESP_LOGI(TAG, "%s", sp ? "▶ 폰 → 헤드셋 소리 시작 (통화 상대 목소리가 USB 로 옴)"
                                   : "■ 폰 → 헤드셋 소리 멈춤");
            speaker_on = sp;
        }
        if (mc != mic_on) {
            ESP_LOGI(TAG, "%s", mc ? "▶ 헤드셋 → 폰 마이크 시작 (폰이 우리 소리를 가져감)"
                                   : "■ 헤드셋 → 폰 마이크 멈춤");
            mic_on = mc;
        }
        if (!sp && !mc) {
            continue;
        }
        char level[24] = "무음";
        if (s.speaker_peak > 0) {
            snprintf(level, sizeof(level), "%d dBFS", (int)lroundf(20.0f * log10f(s.speaker_peak / 32768.0f)));
        }
        ESP_LOGI(TAG, "받음 %u B/s (가장 큰 소리 %s) | 보냄 %u B/s | 되돌릴 소리 %u ms",
                 (unsigned)s.speaker_bytes, sp ? level : "-", (unsigned)s.mic_bytes, (unsigned)s.echo_ms);
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "USB 헤드셋 실험 펌웨어 %s", esp_app_get_description()->version);
    ESP_ERROR_CHECK(audio_test_init());

    uac_device_config_t config = {
        .skip_tinyusb_init = false,   /* USB PHY, TinyUSB 시작과 그 태스크는 usb_device_uac 가 맡는다 */
        .output_cb = audio_test_on_speaker,
        .input_cb = audio_test_on_mic,
        .set_mute_cb = on_mute,
        .set_volume_cb = on_volume,
        .spk_itf_num = ITF_NUM_AUDIO_STREAMING_SPK,
        .mic_itf_num = ITF_NUM_AUDIO_STREAMING_MIC,
    };
    ESP_ERROR_CHECK(uac_device_init(&config));
    ESP_ERROR_CHECK(headset_button_start());

    ESP_LOGI(TAG, "보드의 USB 포트(칩 USB)를 폰에 연결하세요. 로그는 UART 포트로 나옵니다.");
    ESP_LOGI(TAG, "BOOT 버튼: 1번=Play/Pause(안드로이드식 받기·끊기), 2번=Flash(아이폰식), 길게=누른 채");
    report_loop();
}
