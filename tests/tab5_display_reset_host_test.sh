#!/usr/bin/env bash
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
build=$(mktemp -d /tmp/tab5-display-reset.XXXXXX)
trap 'rm -rf "$build"' EXIT
"${CXX:-g++}" -std=c++20 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wsign-conversion \
    -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1 -no-pie \
    -I"$repo/tests/tab5_display_reset_stubs" \
    -I"$repo/components/m5_tab5_component/include" \
    -I"$repo/components/m5_tab5_component/src" \
    "$repo/tests/tab5_display_reset_test.cpp" \
    "$repo/components/m5_tab5_component/src/drivers/extio_pi4ioe5v6408/m5tab5_extio_pi4ioe5v6408.cpp" \
    "$repo/components/m5_tab5_component/src/variants/m5tab5_variant_autodetect.cpp" \
    -o "$build/tab5_display_reset_test"
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 "$build/tab5_display_reset_test"
