// SPDX-License-Identifier: MIT
#include "boot_diagnostics.h"

#include <inttypes.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
const char *const TAG = "boot_diag";
constexpr int64_t REPORT_INTERVAL_US = 5000000;
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
esp_timer_handle_t s_monitor = nullptr;
const char *s_stage = nullptr;
int64_t s_stage_started = 0;
int64_t s_boot_started = 0;
bool s_running = false;

const char *reset_name(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON: return "power_on";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt_watchdog";
    case ESP_RST_TASK_WDT: return "task_watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP: return "deep_sleep";
    case ESP_RST_EXT: return "external";
    default: return "other";
    }
}

void report_wait(void *)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    const bool running = s_running;
    const char *const stage = s_stage;
    const int64_t since = s_stage_started;
    portEXIT_CRITICAL(&s_mux);
    if (running && stage && now - since >= REPORT_INTERVAL_US) {
        // This runs in the ESP timer task, independently of the LVGL mutex.
        // It is a progress diagnostic, not a watchdog reset/retry mechanism.
        ESP_LOGW(TAG, "WAIT stage=%s elapsed=%" PRId64 "ms internal_free=%u psram_free=%u",
                 stage, (now - since) / 1000,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }
}
} // namespace

void boot_diagnostics_start()
{
    s_boot_started = esp_timer_get_time();
    const esp_reset_reason_t reason = esp_reset_reason();
    const esp_app_desc_t *const app = esp_app_get_description();
    ESP_LOGI(TAG, "START reset=%s(%d) app=%s version=%s idf=%s",
             reset_name(reason), (int)reason, app->project_name, app->version, app->idf_ver);
    portENTER_CRITICAL(&s_mux);
    s_running = true;
    portEXIT_CRITICAL(&s_mux);
    const esp_timer_create_args_t cfg = {
        .callback = report_wait,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "boot_diag",
        .skip_unhandled_events = true,
    };
    esp_err_t err = esp_timer_create(&cfg, &s_monitor);
    if (err == ESP_OK) err = esp_timer_start_periodic(s_monitor, REPORT_INTERVAL_US);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Progress monitor unavailable: %s (stage logs remain enabled)", esp_err_to_name(err));
        if (s_monitor) {
            esp_timer_delete(s_monitor);
            s_monitor = nullptr;
        }
    }
}

void boot_diagnostics_stage(const char *name)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    const char *const previous = s_stage;
    const int64_t previous_start = s_stage_started;
    s_stage = name;
    s_stage_started = now;
    portEXIT_CRITICAL(&s_mux);
    if (previous) {
        ESP_LOGI(TAG, "LEAVE stage=%s elapsed=%" PRId64 "ms", previous, (now - previous_start) / 1000);
    }
    ESP_LOGI(TAG, "ENTER stage=%s boot=%" PRId64 "ms internal_free=%u internal_largest=%u psram_free=%u main_stack_min=%u",
             name, (now - s_boot_started) / 1000,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)uxTaskGetStackHighWaterMark(nullptr));
}

void boot_diagnostics_finish(esp_err_t result)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    const char *const stage = s_stage;
    const int64_t since = s_stage_started;
    s_running = false;
    s_stage = nullptr;
    portEXIT_CRITICAL(&s_mux);
    if (s_monitor) {
        esp_timer_stop(s_monitor);
        esp_timer_delete(s_monitor);
        s_monitor = nullptr;
    }
    if (result == ESP_OK) {
        ESP_LOGI(TAG, "COMPLETE stage=%s elapsed=%" PRId64 "ms total=%" PRId64 "ms",
                 stage ? stage : "none", (now - since) / 1000, (now - s_boot_started) / 1000);
    } else {
        ESP_LOGE(TAG, "FAILED stage=%s elapsed=%" PRId64 "ms total=%" PRId64 "ms error=%s",
                 stage ? stage : "none", (now - since) / 1000,
                 (now - s_boot_started) / 1000, esp_err_to_name(result));
    }
}
