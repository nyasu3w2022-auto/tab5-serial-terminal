#pragma once
// Test-only host shim, not a replacement for ESP-IDF scheduling.
#include <cstdint>
#include <mutex>
#include <thread>
#include <chrono>
using TickType_t = uint32_t;
using BaseType_t = int;
using UBaseType_t = unsigned;
using portMUX_TYPE = std::recursive_mutex;
#define portMUX_INITIALIZER_UNLOCKED {}
#define portENTER_CRITICAL(m) ((m)->lock())
#define portEXIT_CRITICAL(m) ((m)->unlock())
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY UINT32_MAX
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) (static_cast<TickType_t>(ms))
#define taskYIELD() std::this_thread::yield()
