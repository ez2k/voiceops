/* TinyUSB 설정: usb_device_uac 의 오디오 설정(tusb_config_uac.h) + 버튼용 HID 하나.
 * esp-iot-solution examples/usb/device/usb_extend_screen 의 tusb_config.h 를 따랐다. */
#pragma once

#include "sdkconfig.h"
#include "uac_descriptors.h"
#include "tusb_config_uac.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ESP32-S3 의 USB OTG 는 풀스피드 */
#define CFG_TUSB_RHPORT0_MODE     (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)

#ifndef CFG_TUSB_MCU
#error CFG_TUSB_MCU must be defined
#endif

#define CFG_TUSB_OS               OPT_OS_FREERTOS
#define CFG_TUSB_OS_INC_PATH      freertos/
#define CFG_TUSB_DEBUG            0
#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN        __attribute__((aligned(4)))

#define CFG_TUD_ENABLED           1
#define CFG_TUD_ENDPOINT0_SIZE    64

/* 헤드셋 버튼 */
#define CFG_TUD_HID               1
#define CFG_TUD_HID_EP_BUFSIZE    8

#ifdef __cplusplus
}
#endif
