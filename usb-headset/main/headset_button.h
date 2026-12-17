/* BOOT 버튼(GPIO0)을 헤드셋 버튼으로: 누름 패턴(gesture.h)에 따라 폰에 HID 버튼 보고를 보낸다. */
#pragma once

#include "esp_err.h"

esp_err_t headset_button_start(void);
