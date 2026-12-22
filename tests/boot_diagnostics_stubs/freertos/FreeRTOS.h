// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

struct portMUX_TYPE { bool locked; };
#define portMUX_INITIALIZER_UNLOCKED {false}
using UBaseType_t = uint32_t;
using TaskHandle_t = void *;

void boot_diagnostics_test_enter_critical(portMUX_TYPE *mux);
void boot_diagnostics_test_exit_critical(portMUX_TYPE *mux);
#define portENTER_CRITICAL(mux) boot_diagnostics_test_enter_critical(mux)
#define portEXIT_CRITICAL(mux) boot_diagnostics_test_exit_critical(mux)
