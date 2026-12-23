// SPDX-License-Identifier: MIT
// Links main/boot_diagnostics.cpp as its own translation unit. No copied logic.
#include "boot_diagnostics.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/task.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
[[noreturn]] void fail(const char *condition, int line)
{
    std::fprintf(stderr, "boot_diagnostics_test.cpp:%d: CHECK failed: %s\n", line, condition);
    std::abort();
}
#define CHECK(condition) do { if (!(condition)) fail(#condition, __LINE__); } while (false)

struct Log {
    char level;
    std::string tag;
    std::string message;
};
std::vector<Log> logs;
std::vector<std::string> timer_events;
constexpr int64_t BOOT_US = 123000000;
constexpr int64_t INTERVAL_US = 5000000;
int64_t now_us = BOOT_US;
esp_reset_reason_t reset_reason = ESP_RST_POWERON;
const esp_app_desc_t app = {"test-version", "host-app", "mock-idf"};
esp_err_t create_error = ESP_OK;
esp_err_t start_error = ESP_OK;
esp_timer_handle_t live_timer = nullptr;
esp_timer_cb_t captured_callback = nullptr;
void *captured_arg = nullptr;
unsigned create_calls = 0;
unsigned start_calls = 0;
unsigned stop_calls = 0;
unsigned delete_calls = 0;
unsigned critical_depth = 0;
unsigned free_reads = 0;
unsigned largest_reads = 0;
unsigned stack_reads = 0;
size_t internal_free = 120123;
size_t internal_largest = 48123;
size_t psram_free = 7000123;
UBaseType_t stack_min = 777;

void reset_mocks()
{
    CHECK(live_timer == nullptr);
    CHECK(critical_depth == 0);
    logs.clear();
    timer_events.clear();
    now_us = BOOT_US;
    reset_reason = ESP_RST_POWERON;
    create_error = start_error = ESP_OK;
    captured_callback = nullptr;
    captured_arg = nullptr;
    create_calls = start_calls = stop_calls = delete_calls = 0;
    free_reads = largest_reads = stack_reads = 0;
    internal_free = 120123;
    internal_largest = 48123;
    psram_free = 7000123;
    stack_min = 777;
}

void expect_log(size_t index, char level, const std::string &message)
{
    CHECK(index < logs.size());
    CHECK(logs[index].level == level);
    CHECK(logs[index].tag == "boot_diag");
    if (logs[index].message != message) {
        std::fprintf(stderr, "expected: %s\nactual:   %s\n", message.c_str(), logs[index].message.c_str());
        fail("captured log matches", __LINE__);
    }
}

void fire_timer()
{
    CHECK(captured_callback != nullptr);
    // Deliberately retain the callback separately from the allocated timer so
    // completion tests can simulate an already-dispatched callback after delete.
    captured_callback(captured_arg);
    CHECK(critical_depth == 0);
}

void expect_clean_finish()
{
    CHECK(live_timer == nullptr);
    CHECK(create_calls == 1);
    CHECK(start_calls == 1);
    CHECK(stop_calls == 1);
    CHECK(delete_calls == 1);
    CHECK((timer_events == std::vector<std::string>{"create", "start", "stop", "delete"}));
}

void test_start_reset_reasons()
{
    struct Reason { esp_reset_reason_t value; const char *name; };
    const Reason reasons[] = {
        {ESP_RST_POWERON, "power_on"}, {ESP_RST_SW, "software"},
        {ESP_RST_PANIC, "panic"}, {ESP_RST_INT_WDT, "interrupt_watchdog"},
        {ESP_RST_TASK_WDT, "task_watchdog"}, {ESP_RST_WDT, "watchdog"},
        {ESP_RST_BROWNOUT, "brownout"}, {ESP_RST_DEEPSLEEP, "deep_sleep"},
        {ESP_RST_EXT, "external"}, {ESP_RST_UNKNOWN, "other"}, {ESP_RST_SDIO, "other"},
    };
    for (const Reason &reason : reasons) {
        reset_mocks();
        reset_reason = reason.value;
        boot_diagnostics_start();
        CHECK(logs.size() == 1);
        expect_log(0, 'I', "START reset=" + std::string(reason.name) + "(" +
                   std::to_string(static_cast<int>(reason.value)) +
                   ") app=host-app version=test-version idf=mock-idf");
        CHECK(free_reads == 0 && largest_reads == 0 && stack_reads == 0);
        now_us += INTERVAL_US;
        fire_timer(); // No stage has been entered: no WAIT, no heap queries.
        CHECK(logs.size() == 1);
        CHECK(free_reads == 0 && largest_reads == 0 && stack_reads == 0);
        boot_diagnostics_finish(ESP_OK);
        CHECK(logs.size() == 2);
        CHECK(logs.back().message.find("COMPLETE stage=none ") == 0);
        expect_clean_finish();
    }
    std::puts("  START: reset reason mappings, app metadata, no-stage callback: PASS");
}

void test_stage_elapsed_and_memory()
{
    reset_mocks();
    boot_diagnostics_start();
    now_us = BOOT_US + 125999;
    boot_diagnostics_stage("power");
    CHECK(logs.size() == 2); // First stage must not invent a LEAVE.
    expect_log(1, 'I', "ENTER stage=power boot=125ms internal_free=120123 internal_largest=48123 psram_free=7000123 main_stack_min=777");
    CHECK(free_reads == 2 && largest_reads == 1 && stack_reads == 1);

    internal_free = 110456;
    internal_largest = 35456;
    psram_free = 6000456;
    stack_min = 555;
    now_us += 2500250;
    boot_diagnostics_stage("lcd");
    CHECK(logs.size() == 4);
    expect_log(2, 'I', "LEAVE stage=power elapsed=2500ms");
    expect_log(3, 'I', "ENTER stage=lcd boot=2626ms internal_free=110456 internal_largest=35456 psram_free=6000456 main_stack_min=555");
    CHECK(free_reads == 4 && largest_reads == 2 && stack_reads == 2);

    now_us += 400750;
    boot_diagnostics_finish(ESP_OK);
    CHECK(logs.size() == 5);
    expect_log(4, 'I', "COMPLETE stage=lcd elapsed=400ms total=3026ms");
    expect_clean_finish();
    std::puts("  stages: ENTER/LEAVE ordering, elapsed truncation, fresh heap/stack values: PASS");
}

void test_wait_boundary_and_stage_switch()
{
    reset_mocks();
    boot_diagnostics_start();
    now_us += 6000000;
    fire_timer();
    CHECK(logs.size() == 1); // Boot age alone is not stage age.
    const int64_t first_stage_us = now_us;
    boot_diagnostics_stage("i2c_init");
    CHECK(logs.size() == 2);
    const unsigned entry_free_reads = free_reads;
    fire_timer();
    now_us = first_stage_us + INTERVAL_US - 1;
    fire_timer();
    CHECK(logs.size() == 2);
    CHECK(free_reads == entry_free_reads);

    now_us = first_stage_us + INTERVAL_US;
    internal_free = 100001;
    psram_free = 5000001;
    fire_timer();
    CHECK(logs.size() == 3);
    expect_log(2, 'W', "WAIT stage=i2c_init elapsed=5000ms internal_free=100001 psram_free=5000001");
    CHECK(free_reads == entry_free_reads + 2);
    CHECK(largest_reads == 1 && stack_reads == 1); // Timer does not query main task stack.

    now_us = first_stage_us + INTERVAL_US * 2;
    fire_timer();
    expect_log(3, 'W', "WAIT stage=i2c_init elapsed=10000ms internal_free=100001 psram_free=5000001");
    const int64_t second_stage_us = now_us + 123000;
    now_us = second_stage_us;
    boot_diagnostics_stage("lvgl_init");
    CHECK(logs.size() == 6);
    expect_log(4, 'I', "LEAVE stage=i2c_init elapsed=10123ms");
    const size_t after_switch = logs.size();
    const unsigned after_switch_free_reads = free_reads;
    fire_timer();
    now_us = second_stage_us + INTERVAL_US - 1;
    fire_timer();
    CHECK(logs.size() == after_switch);
    CHECK(free_reads == after_switch_free_reads);
    now_us = second_stage_us + INTERVAL_US;
    fire_timer();
    CHECK(logs.size() == after_switch + 1);
    expect_log(after_switch, 'W', "WAIT stage=lvgl_init elapsed=5000ms internal_free=100001 psram_free=5000001");
    boot_diagnostics_finish(ESP_OK);
    expect_clean_finish();
    std::puts("  WAIT: exact 5-second boundary, repeat reporting, stage timer reset: PASS");
}

void test_finish_stops_callbacks(esp_err_t result)
{
    reset_mocks();
    boot_diagnostics_start();
    now_us += 100000;
    boot_diagnostics_stage("display_ready");
    now_us += INTERVAL_US;
    fire_timer();
    CHECK(logs.back().message.find("WAIT stage=display_ready ") == 0);
    now_us += 250123;
    boot_diagnostics_finish(result);
    CHECK(logs.size() == 4);
    if (result == ESP_OK) {
        expect_log(3, 'I', "COMPLETE stage=display_ready elapsed=5250ms total=5350ms");
    } else {
        expect_log(3, 'E', "FAILED stage=display_ready elapsed=5250ms total=5350ms error=ESP_FAIL");
    }
    expect_clean_finish();
    const unsigned finished_free_reads = free_reads;
    const size_t finished_log_count = logs.size();
    for (unsigned i = 0; i < 3; ++i) {
        now_us += INTERVAL_US;
        fire_timer(); // A callback already queued before stop/delete stays silent.
    }
    CHECK(logs.size() == finished_log_count);
    CHECK(free_reads == finished_free_reads);
    boot_diagnostics_finish(result); // A second cleanup must not use the deleted handle.
    expect_clean_finish();
    std::puts(result == ESP_OK ? "  COMPLETE: stop/delete and stale callback suppression: PASS" :
                               "  FAILED: error context, stop/delete and stale callback suppression: PASS");
}

void test_timer_failure(bool fail_create)
{
    reset_mocks();
    if (fail_create) create_error = ESP_ERR_NO_MEM;
    else start_error = ESP_ERR_INVALID_STATE;
    boot_diagnostics_start();
    CHECK(logs.size() == 2);
    expect_log(1, 'W', fail_create ?
        "Progress monitor unavailable: ESP_ERR_NO_MEM (stage logs remain enabled)" :
        "Progress monitor unavailable: ESP_ERR_INVALID_STATE (stage logs remain enabled)");
    CHECK(live_timer == nullptr);
    CHECK(create_calls == 1);
    CHECK(start_calls == (fail_create ? 0U : 1U));
    CHECK(stop_calls == 0);
    CHECK(delete_calls == (fail_create ? 0U : 1U));
    CHECK(timer_events == (fail_create ? std::vector<std::string>{"create"} :
                                        std::vector<std::string>{"create", "start", "delete"}));
    now_us += 200000;
    boot_diagnostics_stage("early");
    expect_log(2, 'I', "ENTER stage=early boot=200ms internal_free=120123 internal_largest=48123 psram_free=7000123 main_stack_min=777");
    now_us += 6000000;
    boot_diagnostics_stage("late");
    expect_log(3, 'I', "LEAVE stage=early elapsed=6000ms");
    expect_log(4, 'I', "ENTER stage=late boot=6200ms internal_free=120123 internal_largest=48123 psram_free=7000123 main_stack_min=777");
    boot_diagnostics_finish(ESP_FAIL);
    CHECK(logs.size() == 6);
    expect_log(5, 'E', "FAILED stage=late elapsed=0ms total=6200ms error=ESP_FAIL");
    CHECK(live_timer == nullptr && stop_calls == 0);
    CHECK(delete_calls == (fail_create ? 0U : 1U)); // finish cannot delete twice.
    CHECK(free_reads == 4 && largest_reads == 2 && stack_reads == 2);
    std::puts(fail_create ? "  timer create failure: graceful logging, no handle leak: PASS" :
                           "  timer start failure: allocated handle deleted, stage logs remain: PASS");
}
} // namespace

struct boot_diagnostics_test_timer {
    bool active = false;
};

const char *esp_err_to_name(esp_err_t error)
{
    switch (error) {
    case ESP_OK: return "ESP_OK";
    case ESP_FAIL: return "ESP_FAIL";
    case ESP_ERR_NO_MEM: return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_STATE: return "ESP_ERR_INVALID_STATE";
    default: fail("known mocked error", __LINE__);
    }
}

const esp_app_desc_t *esp_app_get_description() { return &app; }
esp_reset_reason_t esp_reset_reason() { return reset_reason; }
int64_t esp_timer_get_time() { return now_us; }

void boot_diagnostics_test_log(char level, const char *tag, const char *format, ...)
{
    CHECK(critical_depth == 0); // Logging must not hold the spinlock.
    char buffer[1024];
    va_list args;
    va_start(args, format);
    const int length = std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    CHECK(length >= 0 && static_cast<size_t>(length) < sizeof(buffer));
    logs.push_back({level, tag, buffer});
}

size_t heap_caps_get_free_size(uint32_t caps)
{
    CHECK(critical_depth == 0);
    ++free_reads;
    if (caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) return internal_free;
    CHECK(caps == MALLOC_CAP_SPIRAM);
    return psram_free;
}

size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    CHECK(critical_depth == 0);
    CHECK(caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    ++largest_reads;
    return internal_largest;
}

UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task)
{
    CHECK(critical_depth == 0);
    CHECK(task == nullptr);
    ++stack_reads;
    return stack_min;
}

void boot_diagnostics_test_enter_critical(portMUX_TYPE *mux)
{
    CHECK(mux != nullptr && !mux->locked);
    CHECK(critical_depth == 0);
    mux->locked = true;
    ++critical_depth;
}

void boot_diagnostics_test_exit_critical(portMUX_TYPE *mux)
{
    CHECK(mux != nullptr && mux->locked);
    CHECK(critical_depth == 1);
    mux->locked = false;
    --critical_depth;
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *timer)
{
    CHECK(critical_depth == 0);
    CHECK(args != nullptr && timer != nullptr);
    CHECK(args->callback != nullptr && args->arg == nullptr);
    CHECK(args->dispatch_method == ESP_TIMER_TASK);
    CHECK(std::string(args->name) == "boot_diag");
    CHECK(args->skip_unhandled_events);
    CHECK(live_timer == nullptr);
    ++create_calls;
    timer_events.emplace_back("create");
    if (create_error != ESP_OK) return create_error; // SDK failure leaves output untouched.
    live_timer = new boot_diagnostics_test_timer;
    *timer = live_timer;
    captured_callback = args->callback;
    captured_arg = args->arg;
    return ESP_OK;
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period)
{
    CHECK(critical_depth == 0);
    CHECK(timer != nullptr && timer == live_timer && !timer->active);
    CHECK(period == static_cast<uint64_t>(INTERVAL_US));
    ++start_calls;
    timer_events.emplace_back("start");
    if (start_error != ESP_OK) return start_error;
    timer->active = true;
    return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    CHECK(critical_depth == 0);
    CHECK(timer != nullptr && timer == live_timer && timer->active);
    ++stop_calls;
    timer_events.emplace_back("stop");
    timer->active = false;
    return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t timer)
{
    CHECK(critical_depth == 0);
    CHECK(timer != nullptr && timer == live_timer && !timer->active);
    ++delete_calls;
    timer_events.emplace_back("delete");
    delete timer;
    live_timer = nullptr;
    return ESP_OK;
}

int main()
{
    test_start_reset_reasons();
    test_stage_elapsed_and_memory();
    test_wait_boundary_and_stage_switch();
    test_finish_stops_callbacks(ESP_OK);
    test_finish_stops_callbacks(ESP_FAIL);
    test_timer_failure(true);
    test_timer_failure(false);
    CHECK(live_timer == nullptr && critical_depth == 0);
    std::puts("boot_diagnostics_test: PASS");
}
