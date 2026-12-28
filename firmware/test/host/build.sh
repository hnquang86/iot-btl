#!/usr/bin/env bash
# Cần g++, libmbedtls-dev và thư viện đã được PlatformIO tải về (chạy "pio run" ở node_main trước),
# hoặc đặt LIBS trỏ tới thư mục chứa ArduinoJson và PubSubClient.
set -euo pipefail
cd "$(dirname "$0")"
MAIN=../../node_main
LIBS=${LIBS:-$MAIN/.pio/libdeps/yolo_uno}
VERSION=${1:-1.0.0}
TFL=$MAIN/lib/TensorFlowLite_ESP32/src
FLAGS="-std=gnu++17 -O1 -g -w -fpermissive -DTF_LITE_STATIC_MEMORY -DTF_LITE_DISABLE_X86_NEON -DMQTT_MAX_PACKET_SIZE=4352 -DFW_VERSION=\"$VERSION\" -Ishim -I$MAIN/include -I../../shared -I$TFL -I$LIBS/ArduinoJson/src -I$LIBS/PubSubClient/src"
mkdir -p obj
if [ ! -f obj/tfl.a ]; then
  (cd obj && find "../$TFL" \( -name '*.cpp' -o -name '*.cc' -o -name '*.c' \) | grep -vE 'examples|/esp/|esp_nn|_test' > list.txt
   n=0; while read -r f; do n=$((n+1)); echo "$f obj/$n.o"; done < list.txt) > obj/jobs.txt || true
  sed 's#^\.\./##' obj/jobs.txt | xargs -P "$(nproc)" -L1 sh -c 'case "$0" in *.c) gcc -O1 -w -DTF_LITE_STATIC_MEMORY -I'"$TFL"' -c "$0" -o "$1";; *) g++ '"$FLAGS"' -c "$0" -o "$1";; esac || echo "bo qua $0" >&2'
  ar rcs obj/tfl.a obj/*.o
fi
g++ $FLAGS sim_main.cpp $MAIN/src/coreiot_client.cpp $MAIN/src/fan.cpp $MAIN/src/shared_context.cpp \
  "$LIBS/PubSubClient/src/PubSubClient.cpp" obj/tfl.a -lmbedcrypto -lpthread -o "sim-$VERSION"
echo "Da tao sim-$VERSION"
