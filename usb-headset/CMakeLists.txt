cmake_minimum_required(VERSION 3.22)

# 빌드 번호는 단독형 펌웨어와 같다 (CI 의 CALLBRIDGE_BUILD, 직접 빌드하면 "dev").
if(DEFINED ENV{CALLBRIDGE_BUILD})
    set(PROJECT_VER "$ENV{CALLBRIDGE_BUILD}")
else()
    set(PROJECT_VER "dev")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(callbridge_usb_headset)
