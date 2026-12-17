idf_component_register(SRCS "main.c" "audio_test.c" "gesture.c" "headset_button.c"
                       INCLUDE_DIRS "." "tusb")

# 오디오(usb_device_uac)에 버튼(HID)을 더한 복합 장치: TinyUSB 설정(tusb_config.h)과
# 디스크립터(usb_descriptors.c)를 이 프로젝트가 낸다 (CONFIG_USB_DEVICE_UAC_AS_PART).
# esp-iot-solution 의 examples/usb/device/usb_extend_screen 과 같은 방식.
idf_component_get_property(uac_dir espressif__usb_device_uac COMPONENT_DIR)
idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
target_include_directories(${tusb_lib} PUBLIC "${CMAKE_CURRENT_LIST_DIR}/tusb" "${uac_dir}/tusb_uac")
target_sources(${tusb_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/tusb/usb_descriptors.c")
cmake_policy(SET CMP0079 NEW)
target_link_libraries(${tusb_lib} PRIVATE ${COMPONENT_LIB})
