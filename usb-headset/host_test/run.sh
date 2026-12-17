#!/bin/sh
# USB 헤드셋 실험 펌웨어의 순수 로직(버튼 누름 패턴)을 PC 에서 시험한다.
set -e
cd "$(dirname "$0")"
OUT=${TMPDIR:-/tmp}/callbridge_usb_headset_test
cc -std=gnu17 -Wall -Wextra -Werror -I ../main test_gesture.c ../main/gesture.c -o "$OUT-gesture"
"$OUT-gesture"
