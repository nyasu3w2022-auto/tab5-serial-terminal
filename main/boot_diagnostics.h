// SPDX-License-Identifier: MIT
#pragma once

#include "esp_err.h"

// Called by app_main only. Stage names must have static storage duration.
// The monitor uses no LCD/I2C/SD/Flash operations and stops at main-loop entry.
void boot_diagnostics_start();
void boot_diagnostics_stage(const char *name);
void boot_diagnostics_finish(esp_err_t result);
