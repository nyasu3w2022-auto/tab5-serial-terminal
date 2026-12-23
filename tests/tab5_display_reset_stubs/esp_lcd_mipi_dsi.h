#pragma once
#include "esp_lcd_panel_io.h"
using esp_lcd_dsi_bus_handle_t = void*;
constexpr int MIPI_DSI_PHY_CLK_SRC_DEFAULT = 0;
struct esp_lcd_dsi_bus_config_t {
    int bus_id;
    int num_data_lanes;
    int phy_clk_src;
    int lane_bit_rate_mbps;
};
struct esp_lcd_dbi_io_config_t {
    unsigned virtual_channel;
    unsigned lcd_cmd_bits;
    unsigned lcd_param_bits;
};
esp_err_t esp_lcd_new_dsi_bus(const esp_lcd_dsi_bus_config_t* config, esp_lcd_dsi_bus_handle_t* out);
esp_err_t esp_lcd_del_dsi_bus(esp_lcd_dsi_bus_handle_t bus);
esp_err_t esp_lcd_new_panel_io_dbi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dbi_io_config_t* config,
                                    esp_lcd_panel_io_handle_t* out);
