/* USB 인터페이스 번호와 헤드셋 버튼 보고(HID report) 비트. 디스크립터 본체는 usb_descriptors.c. */
#pragma once

enum {
    ITF_NUM_AUDIO_CONTROL = 0,
    ITF_NUM_AUDIO_STREAMING_SPK,   /* 폰 → 헤드셋 (통화 상대 목소리) */
    ITF_NUM_AUDIO_STREAMING_MIC,   /* 헤드셋 → 폰 (우리 쪽 목소리) */
    ITF_NUM_HID,                   /* 헤드셋 버튼 */
    ITF_NUM_TOTAL
};

/* 버튼 보고는 1바이트. 버튼 두 개를 둔다 — 안드로이드와 아이폰이 기대하는 버튼이 다르다.
 * - Play/Pause (Consumer 0x0C, 0xCD): 안드로이드 USB 헤드셋 규격의 기능 A (받기·끊기)
 * - Flash (Telephony 0x0B, 0x21): 애플 헤드셋 리모컨 예시 디스크립터의 가운데 버튼 */
#define HEADSET_KEY_PLAY_PAUSE  0x01
#define HEADSET_KEY_FLASH       0x02
