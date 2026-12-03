/*
 * 통화 흐름: 폰(블루투스 HFP) ⇄ 서버(상시 연결)
 *
 * 받을지·걸지·끊을지는 서버가 정한다. 기기는 폰 이벤트를 서버에 알리고, 서버 명령대로 폰을 움직이고,
 * AI 가 맡은 통화의 음성을 서버와 주고받는다. 서버 연결이 끊기면 AI 가 맡은 통화는 사람에게 넘긴다.
 *
 * 폰·서버 콜백은 모두 큐로 받아 agent 태스크 하나에서 순서대로 처리한다.
 */
#pragma once

#include "settings.h"

/* 블루투스(phone)와 agent 태스크를 시작한다. */
void agent_start(void);

/* 서버에 연결한다 (끊기면 스스로 다시 붙는다). Wi-Fi(esp_netif)를 시작한 뒤에 부른다. */
void agent_connect(const settings_t *settings);
