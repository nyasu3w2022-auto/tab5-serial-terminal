#pragma once
#include "esp_log.h"
#define ESP_RETURN_ON_ERROR(expression, tag, ...) do { \
    const esp_err_t check_err = (expression); \
    if (check_err != ESP_OK) { ESP_LOGE(tag, __VA_ARGS__); return check_err; } \
} while (0)
#define ESP_GOTO_ON_ERROR(expression, label, tag, ...) do { \
    ret = (expression); \
    if (ret != ESP_OK) { ESP_LOGE(tag, __VA_ARGS__); goto label; } \
} while (0)
