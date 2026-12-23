// SPDX-License-Identifier: MIT
#pragma once

using esp_err_t = int;
inline constexpr esp_err_t ESP_OK = 0;
inline constexpr esp_err_t ESP_FAIL = -1;
inline constexpr esp_err_t ESP_ERR_NO_MEM = 0x101;
inline constexpr esp_err_t ESP_ERR_INVALID_STATE = 0x103;

const char *esp_err_to_name(esp_err_t error);
