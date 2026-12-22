#pragma once
#include <cstdint>
#include "esp_err.h"
using i2c_bus_handle_t = void*;
struct MockDevice;
using i2c_bus_device_handle_t = MockDevice*;
i2c_bus_device_handle_t i2c_bus_device_create(i2c_bus_handle_t bus, uint8_t addr, uint32_t speed);
esp_err_t i2c_bus_device_delete(i2c_bus_device_handle_t* dev);
esp_err_t i2c_bus_write_byte(i2c_bus_device_handle_t dev, uint8_t reg, uint8_t value);
esp_err_t i2c_bus_read_byte(i2c_bus_device_handle_t dev, uint8_t reg, uint8_t* value);
esp_err_t i2c_bus_read_reg16(i2c_bus_device_handle_t dev, uint16_t reg, uint8_t count, uint8_t* value);
