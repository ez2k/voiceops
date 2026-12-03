/*
 * USB 시리얼 설정 콘솔 — 설치 페이지(web/install.html)가 이 명령들을 보낸다.
 *
 *   cfg show                      현재 설정 보기 (접속 키·비밀번호는 가림)
 *   cfg set <키> <값>             wifi_ssid, wifi_pass, server, key
 *   cfg reboot                    재부팅 (바뀐 설정 적용)
 *   pair                          새 폰 페어링 허용
 *   status                        블루투스·Wi-Fi·서버·메모리 상태
 *
 * 응답은 "cfg ok …", "cfg err …", "cfg value …" 처럼 "cfg " 로 시작하는 줄이다.
 */
#pragma once

#include "settings.h"

void console_start(const settings_t *running);
