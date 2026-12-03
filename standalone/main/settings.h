/*
 * 기기 설정 (NVS 에 저장, 재부팅하면 적용)
 *
 * 설치 페이지(web/install.html)나 시리얼 터미널에서 "cfg ..." 명령으로 바꾼다 (console.c).
 * 비서 설정(인사말, 받을지 등)은 서버에 있다 — 기기는 Wi-Fi 와 서버 주소·접속 키만 안다.
 */
#pragma once

#include "esp_err.h"

typedef struct {
    char wifi_ssid[33];
    char wifi_pass[65];
    char server[128];   /* 서버 주소: https://… (또는 시험용 http://…) — 웹 페이지와 같은 주소 */
    char key[128];      /* 접속 키 */
} settings_t;

void settings_load(settings_t *s);

/* key: wifi_ssid, wifi_pass, server, key */
esp_err_t settings_set(const char *key, const char *value);
