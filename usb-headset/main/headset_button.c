#include "headset_button.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tusb.h"

#include "gesture.h"
#include "usb_descriptors.h"

#define BUTTON_GPIO   GPIO_NUM_0   /* 개발 보드의 BOOT 버튼 (누르면 LOW) */
#define POLL_MS       10
#define TAP_MS        100          /* 짧게 누름: 누른 보고 → 이만큼 뒤 뗀 보고 */

static const char *TAG = "button";

static volatile uint8_t s_report;   /* 지금 폰에 알린 버튼 상태 (GET_REPORT 에도 답한다) */

static const char *key_name(gesture_key_t key)
{
    return key == GESTURE_KEY_FLASH ? "Flash(아이폰식)" : "Play/Pause(안드로이드식)";
}

static uint8_t key_bit(gesture_key_t key)
{
    return key == GESTURE_KEY_FLASH ? HEADSET_KEY_FLASH : HEADSET_KEY_PLAY_PAUSE;
}

static bool send_report(uint8_t report)
{
    for (int i = 0; i < 20 && !tud_hid_ready(); i++) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (!tud_hid_ready() || !tud_hid_report(0, &report, sizeof(report))) {
        ESP_LOGW(TAG, "버튼 신호를 보내지 못했습니다 — 폰이 헤드셋으로 인식한 상태인지 확인하세요");
        return false;
    }
    s_report = report;
    return true;
}

static void button_task(void *arg)
{
    gesture_t g;
    gesture_init(&g, (uint32_t)(esp_timer_get_time() / 1000));
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        bool pressed = gpio_get_level(BUTTON_GPIO) == 0;
        gesture_action_t a = gesture_feed(&g, pressed, (uint32_t)(esp_timer_get_time() / 1000));
        if (a.kind == GESTURE_NONE) {
            continue;
        }
        uint8_t bit = key_bit(a.key);
        switch (a.kind) {
        case GESTURE_TAP:
            ESP_LOGI(TAG, "버튼 %s 짧게 보냄", key_name(a.key));
            if (send_report(bit)) {
                vTaskDelay(pdMS_TO_TICKS(TAP_MS));
                send_report(0);
            }
            break;
        case GESTURE_DOWN:
            ESP_LOGI(TAG, "버튼 %s 누른 채 (BOOT 를 떼면 놓음)", key_name(a.key));
            send_report(bit);
            break;
        case GESTURE_UP:
            ESP_LOGI(TAG, "버튼 %s 놓음", key_name(a.key));
            send_report(0);
            break;
        case GESTURE_NONE:
            break;
        }
    }
}

esp_err_t headset_button_start(void)
{
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) {
        return err;
    }
    return xTaskCreate(button_task, "button", 3072, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    (void)instance;
    (void)report_id;
    if (report_type != HID_REPORT_TYPE_INPUT || reqlen < 1) {
        return 0;
    }
    buffer[0] = s_report;
    return 1;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
{
    (void)instance;
    (void)report_id;
    (void)report_type;
    (void)buffer;
    (void)bufsize;
}
