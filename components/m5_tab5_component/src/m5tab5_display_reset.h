/*
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "drivers/extio_pi4ioe5v6408/m5tab5_extio_pi4ioe5v6408.h"
#include "m5tab5_variant_ids.h"

namespace m5::tab5 {

// Unknown panels must also be safe for ST7121/ST7123. The legacy panel's
// push-pull release is selected only after its variant has been resolved.
inline bool m5tab5_lcd_reset_uses_pullup(M5TAB5_VariantId variant)
{
    return variant != M5TAB5_VARIANT_REFERENCE && variant != M5TAB5_VARIANT_TAB5_LCD_ILI9881_TOUCH_GT911;
}

inline const char* m5tab5_lcd_reset_mode(M5TAB5_VariantId variant)
{
    return m5tab5_lcd_reset_uses_pullup(variant) ? "output-low/input-pullup" : "output-low/output-high";
}

// No expander reset or whole-register initialization here: detection must not
// disturb unrelated power, antenna, amplifier, or camera pins. TP_RST retains
// its existing output-high prerequisite; only LCD_RST changes release mode.
inline esp_err_t m5tab5_prepare_display_probe(m5tab5_extio_pi4ioe5v6408_t* dev)
{
    esp_err_t err = m5tab5_extio_pi4ioe5v6408_set_pin_mode(
        dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_4, M5TAB5_EXTIO_PI4IOE5V6408_PIN_INPUT_PULLUP);
    if (err != ESP_OK) return err;
    err = m5tab5_extio_pi4ioe5v6408_write_pin(dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_5, true);
    if (err != ESP_OK) return err;
    return m5tab5_extio_pi4ioe5v6408_set_pin_mode(
        dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_5, M5TAB5_EXTIO_PI4IOE5V6408_PIN_OUTPUT);
}

// The delay callback keeps this production sequence host-testable. Preload the
// low latch BEFORE enabling P4 output, including when re-entered after legacy
// operation. A TDDI release never writes a high value to the P4 output latch.
// https://docs.m5stack.com/en/core/Tab5 (Tab5 Screen Reset): push-pull HIGH
// on ST7121/ST7123 LCD_RST affects I2C stability; release as input pull-up.
inline esp_err_t m5tab5_display_reset_sequence(m5tab5_extio_pi4ioe5v6408_t* dev, M5TAB5_VariantId variant,
                                               void (*delay_ms)(uint32_t))
{
    if (delay_ms == nullptr) return ESP_ERR_INVALID_ARG;
    esp_err_t err = m5tab5_extio_pi4ioe5v6408_write_pin(dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_4, false);
    if (err != ESP_OK) return err;
    err = m5tab5_extio_pi4ioe5v6408_set_pin_mode(
        dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_4, M5TAB5_EXTIO_PI4IOE5V6408_PIN_OUTPUT);
    if (err != ESP_OK) return err;
    err = m5tab5_extio_pi4ioe5v6408_write_pin(dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_5, false);
    if (err != ESP_OK) return err;
    delay_ms(100);

    if (m5tab5_lcd_reset_uses_pullup(variant)) {
        err = m5tab5_extio_pi4ioe5v6408_set_pin_mode(
            dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_4, M5TAB5_EXTIO_PI4IOE5V6408_PIN_INPUT_PULLUP);
    } else {
        err = m5tab5_extio_pi4ioe5v6408_write_pin(dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_4, true);
    }
    if (err != ESP_OK) return err;
    err = m5tab5_extio_pi4ioe5v6408_write_pin(dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_5, true);
    if (err != ESP_OK) return err;
    delay_ms(100);
    return ESP_OK;
}

}  // namespace m5::tab5
