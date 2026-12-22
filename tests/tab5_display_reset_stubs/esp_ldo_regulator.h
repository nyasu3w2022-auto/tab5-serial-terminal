#pragma once
#include "esp_err.h"
using esp_ldo_channel_handle_t = void*;
struct esp_ldo_channel_config_t { int chan_id; int voltage_mv; };
esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t* config, esp_ldo_channel_handle_t* out);
esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t channel);
