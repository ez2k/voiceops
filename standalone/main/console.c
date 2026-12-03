#include "console.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "phone.h"
#include "server_link.h"
#include "wifi.h"

#define CONSOLE_UART      UART_NUM_0
#define CONSOLE_LINE_MAX  300

static const settings_t *s_running;

static void reply(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void reply(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    printf("cfg ");
    vprintf(fmt, args);
    printf("\n");
    fflush(stdout);
    va_end(args);
}

static void show(void)
{
    const settings_t *s = s_running;
    size_t key_len = strlen(s->key);
    reply("value wifi_ssid=%s", s->wifi_ssid);
    reply("value wifi_pass=%s", s->wifi_pass[0] ? "(saved)" : "");
    reply("value server=%s", s->server);
    if (key_len > 8) {
        reply("value key=%.4s...%s", s->key, s->key + key_len - 4);
    } else {
        reply("value key=%s", key_len ? "(saved)" : "");
    }
    reply("value version=%s", esp_app_get_description()->version);
    reply("end show");
}

static void handle_line(char *line)
{
    if (strncmp(line, "cfg set ", 8) == 0) {
        char *key = line + 8;
        char *value = strchr(key, ' ');
        if (value == NULL) {
            value = "";
        } else {
            *value++ = '\0';
        }
        esp_err_t err = settings_set(key, value);
        if (err == ESP_OK) {
            reply("ok %s", key);
        } else {
            reply("err %s %s", key, esp_err_to_name(err));
        }
    } else if (strcmp(line, "cfg show") == 0) {
        show();
    } else if (strcmp(line, "cfg reboot") == 0) {
        reply("ok reboot");
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_restart();
    } else if (strcmp(line, "pair") == 0) {
        phone_pair();
        reply("ok pair");
    } else if (strcmp(line, "status") == 0) {
        phone_status_t st;
        phone_get_status(&st);
        reply("status phone=%s peer=%s audio=%d pairing=%d wifi=%d server=%d heap=%u min_heap=%u",
              phone_conn_state_name(st.conn_state), st.peer, st.audio, st.pairing, wifi_connected(),
              server_link_connected(), (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size());
    } else if (line[0] != '\0') {
        reply("err unknown-command");
    }
}

static void console_task(void *arg)
{
    static char line[CONSOLE_LINE_MAX];
    size_t len = 0;
    for (;;) {
        uint8_t c;
        if (uart_read_bytes(CONSOLE_UART, &c, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (c == '\n') {
            line[len] = '\0';
            handle_line(line);
            len = 0;
        } else if (c != '\r' && len < CONSOLE_LINE_MAX - 1) {
            line[len++] = (char)c;
        }
    }
}

void console_start(const settings_t *running)
{
    s_running = running;
    /* 송신 버퍼가 없으면 로그 한 줄마다 찍는 태스크가 115200bps 로 다 나갈 때까지 멈춘다 (400바이트 ≈ 35ms) */
    ESP_ERROR_CHECK(uart_driver_install(CONSOLE_UART, 2048, 2048, 0, NULL, 0));
    uart_vfs_dev_use_driver(CONSOLE_UART);
    xTaskCreate(console_task, "console", 4096, NULL, 3, NULL);
}
