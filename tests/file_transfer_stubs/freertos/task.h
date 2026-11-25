#pragma once
#include "FreeRTOS.h"
using TaskHandle_t = void *;
inline bool ft_test_spawn_tasks = false;
inline const auto ft_test_clock_start = std::chrono::steady_clock::now();
inline TickType_t xTaskGetTickCount() {
    return static_cast<TickType_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - ft_test_clock_start).count());
}
inline void vTaskDelay(TickType_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
inline BaseType_t xTaskCreate(void (*fn)(void *), const char *, uint32_t, void *arg, UBaseType_t, TaskHandle_t *handle) {
    *handle = reinterpret_cast<void *>(1);
    if (ft_test_spawn_tasks) std::thread(fn, arg).detach();
    return pdPASS;
}
inline void xTaskNotifyGive(TaskHandle_t) {}
inline uint32_t ulTaskNotifyTake(BaseType_t, TickType_t timeout) { vTaskDelay(timeout ? (timeout > 5 ? 5 : timeout) : 0); return 0; }
