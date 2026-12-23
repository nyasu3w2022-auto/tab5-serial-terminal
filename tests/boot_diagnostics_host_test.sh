#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$(mktemp -d /tmp/tab5-boot-diagnostics.XXXXXX)"
trap 'rm -rf "$OUT"' EXIT
"${CXX:-g++}" -std=c++20 -Wall -Wextra -Werror -Wpedantic -g \
  -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I"$ROOT/tests/boot_diagnostics_stubs" -I"$ROOT/main" \
  "$ROOT/main/boot_diagnostics.cpp" "$ROOT/tests/boot_diagnostics_test.cpp" \
  -o "$OUT/boot_diagnostics_test"
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  "$OUT/boot_diagnostics_test"
