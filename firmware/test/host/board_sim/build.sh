#!/bin/sh
# Build the host board simulator (Linux or macOS, any C compiler).
# Usage: ./build.sh [LVGL 9.2 source dir] [cJSON dir]
#   defaults: firmware/managed_components/lvgl__lvgl (downloaded by the first `idf.py build`)
#             $IDF_PATH/components/json/cJSON
set -e
here=$(cd "$(dirname "$0")" && pwd)
fw=$(cd "$here/../../.." && pwd)
lvgl=${1:-$fw/managed_components/lvgl__lvgl}
cjson=${2:-$IDF_PATH/components/json/cJSON}
out=${BOARD_SIM_BUILD:-${TMPDIR:-/tmp}/mabcat_board_sim}
[ -f "$lvgl/lvgl.h" ] || { echo "LVGL not found in $lvgl (run idf.py build once, or pass the path)"; exit 1; }
[ -f "$cjson/cJSON.c" ] || { echo "cJSON not found in $cjson (source ESP-IDF's export.sh, or pass the path)"; exit 1; }
CC=${CC:-cc}
CFLAGS="-O2 -std=gnu11 -DLV_CONF_INCLUDE_SIMPLE -I$here -I$here/stubs -I$lvgl -I$cjson -I$fw/main"
export CC CFLAGS out
mkdir -p "$out/obj"
if [ ! -f "$out/liblvgl.a" ]; then  # LVGL once: about a minute
  echo "building LVGL from $lvgl ..."
  find "$lvgl/src" -name '*.c' | xargs -P "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)" -I{} \
    sh -c 'o="$out/obj/$(echo "{}" | cksum | cut -d" " -f1).o"; $CC $CFLAGS -w -c "{}" -o "$o"'
  ar rcs "$out/liblvgl.a" "$out"/obj/*.o
fi
$CC $CFLAGS -Wall -Wextra -Wno-unused-parameter -o "$out/board_sim" "$here/sim.c" "$fw/main/mc_board.c" \
  "$fw/main/mc_lesson.c" "$fw/main/mc_face.c" "$cjson/cJSON.c" "$out/liblvgl.a" -lm
echo "$out/board_sim"
