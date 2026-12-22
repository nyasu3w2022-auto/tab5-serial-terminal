#pragma once
#include <cstddef>
#include <cstdint>
#include "esp_err.h"
#include "driver/i2c_master.h"
using esp_lcd_panel_io_handle_t = void*;
struct esp_lcd_panel_io_i2c_config_t {
    uint32_t dev_addr;
    uint32_t scl_speed_hz;
    unsigned control_phase_bytes;
    unsigned lcd_cmd_bits;
    struct { unsigned disable_control_phase; } flags;
};
esp_err_t esp_lcd_new_panel_io_i2c(i2c_master_bus_handle_t bus, const esp_lcd_panel_io_i2c_config_t* config,
                                    esp_lcd_panel_io_handle_t* out);
esp_err_t esp_lcd_panel_io_rx_param(esp_lcd_panel_io_handle_t io, int command, void* data, size_t size);
esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int command, const void* data, size_t size);
esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io);
