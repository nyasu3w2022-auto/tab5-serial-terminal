#!/usr/bin/env python3
"""Compile unchanged production flush functions with minimal LVGL/DSI mocks.
Does not simulate real scanout, PPA hardware or ISR scheduling.
SPDX-License-Identifier: MIT
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "components/m5_tab5_component/src/lvgl_port/lvgl_port_disp.cpp"


def function(text, signature):
    start = text.index(signature + "\n{")
    brace = text.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


PRELUDE = r'''
#include <cassert>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>
#define lvgl_PORT_DSI_SUPPORTED 1
#define lvgl_PORT_PPA_SUPPORTED 1
#define ESP_OK 0
#define pdTRUE 1
#define pdMS_TO_TICKS(v) (v)
using esp_err_t = int;
using SemaphoreHandle_t = void*;
using esp_lcd_panel_handle_t = void*;
using esp_lcd_panel_io_handle_t = void*;
using lv_color_format_t = int;
using lv_display_rotation_t = int;
constexpr int LVGL_DISP_TYPE_DSI = 1;
constexpr int LV_DISPLAY_ROTATION_0 = 0;
constexpr int LV_DISPLAY_ROTATION_90 = 1;
constexpr int LV_DISPLAY_ROTATION_270 = 3;
struct lv_area_t { long x1, y1, x2, y2; };
struct lv_display_t { void* data; bool last = true; };
struct lvgl_disp_ctx_t {
    int disp_type = LVGL_DISP_TYPE_DSI;
    esp_lcd_panel_handle_t panel_handle = nullptr;
    esp_lcd_panel_io_handle_t io_handle = nullptr;
    lv_display_rotation_t current_rotation = LV_DISPLAY_ROTATION_90;
    SemaphoreHandle_t trans_sem = reinterpret_cast<void*>(1);
    bool first_refresh_logged = false;
    uint32_t draw_failures = 0;
    int64_t last_draw_error_us = 0;
    uint32_t hres = 720, vres = 1280;
    struct { unsigned use_ppa = 1, sw_rotate = 1, avoid_tearing = 1, swap_bytes = 0; } flags;
};
static const char *TAG = "lvgl_disp";
static int64_t now_us = 0;
static std::vector<std::string> logs;
static unsigned draws = 0, ready = 0, waits = 0, drains = 0, rotations = 0;
static unsigned failures_before_callback = 0;
static esp_err_t draw_error = 0, rotate_error = 0;
static bool callback_received = false;
static bool require_callback = true;
static void log_capture(const char *tag, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void log_capture(const char *tag, const char *fmt, ...) {
    assert(std::string(tag) == TAG);
    char buffer[512]; va_list args; va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args); va_end(args); logs.emplace_back(buffer);
}
#define ESP_LOGE(tag, ...) log_capture(tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) log_capture(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) log_capture(tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) ((void)0)
static int64_t esp_timer_get_time() { return now_us; }
static const char *esp_err_to_name(esp_err_t err) { return err ? "ESP_FAIL" : "ESP_OK"; }
static void *lv_display_get_driver_data(lv_display_t *d) { return d->data; }
static bool lv_disp_flush_is_last(lv_display_t *d) { return d->last; }
static void lv_disp_flush_ready(lv_display_t *) {
    if (require_callback && draw_error == 0 && rotate_error == 0) assert(callback_received || draws == 0);
    ++ready;
}
static esp_err_t ppa_do_rotate(lvgl_disp_ctx_t *, const void *, lv_area_t *, int, void **out) {
    ++rotations; *out = reinterpret_cast<void*>(2); return rotate_error;
}
static esp_err_t esp_lcd_panel_draw_bitmap(void *, long x1, long y1, long x2, long y2, void *) {
    assert(x1 == 0 && y1 == 0 && x2 == 720 && y2 == 1280); ++draws; return draw_error;
}
static int xSemaphoreTake(void *, unsigned ticks) {
    if (ticks == 0) { ++drains; return 0; }
    assert(ticks == 1000 && ready == 0); ++waits;
    if (waits <= failures_before_callback) { now_us += 1000000; return 0; }
    callback_received = true; return pdTRUE;
}
static size_t lv_area_get_size(const lv_area_t *a) { return (a->x2-a->x1+1)*(a->y2-a->y1+1); }
static void lv_draw_sw_rgb565_swap(void *, size_t) {}
static void reset() {
    now_us = 0; logs.clear(); draws=ready=waits=drains=rotations=0;
    failures_before_callback=0; draw_error=rotate_error=0;
    callback_received=false; require_callback=true;
}
static unsigned count(const char *s) {
    unsigned n=0; for (const auto &l: logs) if (l.find(s)!=std::string::npos) ++n; return n;
}
'''

TEST = r'''
int main() {
    lv_area_t area{0, 0, 719, 1279}; uint8_t color[4]{};
    reset(); lvgl_disp_ctx_t ctx; lv_display_t display{&ctx};
    disp_flush_callback(&display, &area, color);
    assert(draws==1 && ready==1 && waits==1 && drains==1 && rotations==1);
    assert(count("First DSI refresh received")==1 && count("WAIT")==0);
    ready=0; waits=0; callback_received=false;
    disp_flush_callback(&display, &area, color);
    assert(count("First DSI refresh received")==1);

    reset(); ctx=lvgl_disp_ctx_t{}; failures_before_callback=6;
    disp_flush_callback(&display, &area, color);
    assert(ready==1 && waits==7 && callback_received);
    assert(count("DSI refresh WAIT")==2 && count("1s without callback")==1 && count("5s without callback")==1);
    assert(count("buffer retained")==2 && count("resumed after at least 6s")==1);

    reset(); ctx=lvgl_disp_ctx_t{}; draw_error=1;
    disp_flush_callback(&display, &area, color);
    assert(ready==1 && waits==0 && drains==0 && count("draw_bitmap failed")==1);
    assert(!ctx.first_refresh_logged && ctx.draw_failures==1);
    now_us=1000000;
    disp_flush_callback(&display, &area, color);
    assert(ctx.draw_failures==2 && count("draw_bitmap failed")==1);
    now_us=5000000;
    disp_flush_callback(&display, &area, color);
    assert(ctx.draw_failures==3 && count("draw_bitmap failed")==2 && count("failures=3")==1);

    reset(); ctx=lvgl_disp_ctx_t{}; rotate_error=1;
    disp_flush_callback(&display, &area, color);
    assert(ready==1 && draws==0 && waits==0 && count("PPA rotation failed")==1);

    reset(); ctx=lvgl_disp_ctx_t{}; display.last=false;
    disp_flush_callback(&display, &area, color);
    assert(ready==1 && draws==0 && waits==0 && rotations==0 && logs.empty());
    display.last=true;

    reset(); ctx=lvgl_disp_ctx_t{}; ctx.flags.avoid_tearing=0;
    ctx.flags.use_ppa=0; require_callback=false; draw_error=1;
    disp_flush_callback(&display, &area, color);
    assert(ready==1 && draws==1 && waits==0 && count("draw_bitmap failed")==1);
    std::puts("lvgl_flush_diagnostics: production flush/error functions PASS");
}
'''


def main():
    text = SOURCE.read_text()
    parts = [function(text, "static void report_draw_error(lvgl_disp_ctx_t *ctx, esp_err_t error)"),
             function(text, "static void disp_flush_callback(lv_display_t *drv, const lv_area_t *area, uint8_t *color_map)")]
    with tempfile.TemporaryDirectory(prefix="tab5-flush-diag-") as tmp:
        src = Path(tmp) / "test.cpp"
        exe = Path(tmp) / "test"
        src.write_text(PRELUDE + "\n" + "\n".join(parts) + "\n" + TEST)
        cmd = ["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wpedantic", "-g",
               "-fsanitize=address,undefined", "-fno-omit-frame-pointer", str(src), "-o", str(exe)]
        print("+", " ".join(cmd), flush=True)
        subprocess.run(cmd, check=True)
        env = os.environ.copy()
        env.update(ASAN_OPTIONS="detect_leaks=1:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")
        subprocess.run([str(exe)], check=True, env=env)


if __name__ == "__main__":
    main()
