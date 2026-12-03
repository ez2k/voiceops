#!/bin/sh
# 단독형 펌웨어의 C 모듈을 PC 에서 컴파일해 시험한다 (ESP-IDF 는 esp_stubs/ 의 대역).
# server_link.c 는 시스템의 cJSON 을 쓴다 (Ubuntu: libcjson-dev).
set -e
cd "$(dirname "$0")"
MAIN=../main
PHONE=../../components/phone/include
OUT=${TMPDIR:-/tmp}/callbridge_host_test
CFLAGS="-std=gnu17 -D_GNU_SOURCE -Wall -Wextra -Werror -Wno-unused-parameter -I esp_stubs -I $MAIN -I $PHONE"
CJSON_CFLAGS=${CJSON_CFLAGS:--I/usr/include/cjson}
CJSON_LIBS=${CJSON_LIBS:--lcjson}

run() {
    "$1" > "$1.log" || { cat "$1.log"; exit 1; }
    tail -n 1 "$1.log"
}

cc $CFLAGS test_g711.c "$MAIN/g711.c" -o "$OUT-g711"
run "$OUT-g711"

cc $CFLAGS $CJSON_CFLAGS test_server_link.c "$MAIN/server_link.c" "$MAIN/g711.c" "$MAIN/pcm_ring.c" $CJSON_LIBS \
   -o "$OUT-link"
run "$OUT-link"

cc $CFLAGS test_agent.c -o "$OUT-agent"
run "$OUT-agent"
