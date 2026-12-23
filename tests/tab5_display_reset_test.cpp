// Host regression: links the real PI4IO driver and variant autodetect, and calls
// the same reset-sequence helper used by m5_tab5_component.cpp.
#include <array>
#include <algorithm>
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

#include "m5tab5_display_reset.h"
#include "drivers/m5tab5_driver_common.h"
#include "variants/m5tab5_variant_registry.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_ldo_regulator.h"
#include "freertos/task.h"

using namespace m5::tab5;
using Registers = std::array<uint8_t, 256>;
struct MockDevice { uint8_t address; Registers regs; };
struct Event { char kind; uint8_t address; uint8_t reg; uint8_t value; Registers state; };
struct Version { esp_err_t error; uint8_t value; };
static MockDevice low{0x43, {}}, high{0x44, {}}, touch{0x55, {}};
static int bus_token, dsi_token, ldo_token, dbi_token, io_token;
static std::vector<Event> events;
static std::vector<uint32_t> delays;
static std::vector<std::string> logs;
static std::vector<Version> versions;
static size_t version_pos;
static size_t transaction_count, fail_at;
static constexpr esp_err_t injected_error = 0x777;
static bool gt911_ack, raw_only;
static esp_err_t tx_error;
static unsigned raw_reads, panel_reads, dsi_live, ldo_live, dbi_live, io_live;

static void reset_registers(MockDevice& dev)
{
    dev.regs.fill(0);
    dev.regs[M5TAB5_PI4IO_REG_OUT_STATE] = 0xFF;
    dev.regs[M5TAB5_PI4IO_REG_OUT_HI_Z] = 0xFF;
    dev.regs[M5TAB5_PI4IO_REG_PULL_SELECT] = 0xFF;
}
static void setup()
{
    reset_registers(low);
    reset_registers(high);
    reset_registers(touch);
    events.clear(); delays.clear(); logs.clear(); versions.clear();
    version_pos = transaction_count = fail_at = 0;
    gt911_ack = raw_only = false;
    tx_error = ESP_OK;
    raw_reads = panel_reads = dsi_live = ldo_live = dbi_live = io_live = 0;
}
static bool active_high(const Registers& r)
{
    return (r[M5TAB5_PI4IO_REG_IO_DIR] & 0x10) != 0 &&
           (r[M5TAB5_PI4IO_REG_OUT_HI_Z] & 0x10) == 0 &&
           (r[M5TAB5_PI4IO_REG_OUT_STATE] & 0x10) != 0;
}
static bool pulled_high(const Registers& r)
{
    return (r[M5TAB5_PI4IO_REG_PULL_ENABLE] & r[M5TAB5_PI4IO_REG_PULL_SELECT] & 0x10) != 0;
}
static void assert_no_active_high()
{
    for (const auto& e : events) {
        if (e.kind == 'W' && e.address == 0x43) assert(!active_high(e.state));
    }
}
static std::vector<Event> writes()
{
    std::vector<Event> result;
    for (const auto& e : events) if (e.kind == 'W' && e.address == 0x43) result.push_back(e);
    return result;
}
static void assert_unrelated_preserved(const Registers& before)
{
    for (const auto& e : writes()) {
        for (size_t reg = 0; reg < before.size(); ++reg) {
            // Only P4/P5 may change in the detection or board-reset helper.
            assert((e.state[reg] & 0xCF) == (before[reg] & 0xCF));
        }
    }
}
static void clear_trace()
{
    events.clear(); delays.clear(); logs.clear(); transaction_count = fail_at = 0;
}
static m5tab5_extio_pi4ioe5v6408_t device()
{
    m5tab5_extio_pi4ioe5v6408_t dev{};
    dev.i2c_dev = &low;
    dev.i2c_addr = 0x43;
    return dev;
}
static void delay_ms(uint32_t ms) { delays.push_back(ms); }
static void assert_resources_released()
{
    assert(dsi_live == 0 && ldo_live == 0 && dbi_live == 0 && io_live == 0);
}
static bool log_contains(const char* needle)
{
    for (const auto& log : logs) if (log.find(needle) != std::string::npos) return true;
    return false;
}

const char* esp_err_to_name(esp_err_t err) { return err == ESP_OK ? "ESP_OK" : "MOCK_ERROR"; }
void tab5_test_log(const char*, const char* format, ...)
{
    char buffer[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    logs.emplace_back(buffer);
}
void vTaskDelay(TickType_t ticks) { delays.push_back(ticks); }
i2c_bus_device_handle_t i2c_bus_device_create(i2c_bus_handle_t bus, uint8_t addr, uint32_t)
{
    assert(bus != nullptr);
    if (addr == 0x43) return &low;
    if (addr == 0x44) return &high;
    if (addr == 0x55) return &touch;
    return nullptr;
}
esp_err_t i2c_bus_device_delete(i2c_bus_device_handle_t* dev) { *dev = nullptr; return ESP_OK; }
esp_err_t i2c_bus_write_byte(i2c_bus_device_handle_t dev, uint8_t reg, uint8_t value)
{
    ++transaction_count;
    if (fail_at == transaction_count) {
        events.push_back({'F', dev->address, reg, value, dev->regs});
        return injected_error;
    }
    if (reg == M5TAB5_PI4IO_REG_DEVICE_ID && value == 0xFF) reset_registers(*dev);
    else dev->regs[reg] = value;
    events.push_back({'W', dev->address, reg, value, dev->regs});
    return ESP_OK;
}
esp_err_t i2c_bus_read_byte(i2c_bus_device_handle_t dev, uint8_t reg, uint8_t* value)
{
    ++transaction_count;
    if (fail_at == transaction_count) {
        events.push_back({'F', dev->address, reg, 0, dev->regs});
        return injected_error;
    }
    *value = dev->regs[reg];
    events.push_back({'R', dev->address, reg, *value, dev->regs});
    return ESP_OK;
}
static esp_err_t next_version(uint8_t* out)
{
    assert(version_pos < versions.size());
    const auto& version = versions[version_pos++];
    if (version.error == ESP_OK) *out = version.value;
    return version.error;
}
esp_err_t i2c_bus_read_reg16(i2c_bus_device_handle_t dev, uint16_t reg, uint8_t count, uint8_t* value)
{
    assert(dev == &touch && reg == 0 && count == 1);
    ++raw_reads;
    return next_version(value);
}
esp_err_t i2c_master_probe(i2c_master_bus_handle_t, uint16_t addr, int)
{
    return gt911_ack && addr == 0x14 ? ESP_OK : ESP_ERR_NOT_FOUND;
}
esp_err_t gpio_config(const gpio_config_t*) { return ESP_OK; }
esp_err_t gpio_set_level(gpio_num_t, uint32_t) { return ESP_OK; }
esp_err_t gpio_reset_pin(gpio_num_t) { return ESP_OK; }
esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t*, esp_ldo_channel_handle_t* out)
{
    *out = &ldo_token; ++ldo_live; return ESP_OK;
}
esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t) { assert(ldo_live > 0); --ldo_live; return ESP_OK; }
esp_err_t esp_lcd_new_dsi_bus(const esp_lcd_dsi_bus_config_t*, esp_lcd_dsi_bus_handle_t* out)
{
    *out = &dsi_token; ++dsi_live; return ESP_OK;
}
esp_err_t esp_lcd_del_dsi_bus(esp_lcd_dsi_bus_handle_t) { assert(dsi_live > 0); --dsi_live; return ESP_OK; }
esp_err_t esp_lcd_new_panel_io_dbi(esp_lcd_dsi_bus_handle_t, const esp_lcd_dbi_io_config_t*, esp_lcd_panel_io_handle_t* out)
{
    *out = &dbi_token; ++dbi_live; return ESP_OK;
}
esp_err_t esp_lcd_new_panel_io_i2c(i2c_master_bus_handle_t, const esp_lcd_panel_io_i2c_config_t*,
                                    esp_lcd_panel_io_handle_t* out)
{
    *out = &io_token; ++io_live; return ESP_OK;
}
esp_err_t esp_lcd_panel_io_rx_param(esp_lcd_panel_io_handle_t, int command, void* data, size_t size)
{
    assert(command == 0 && size == 1);
    ++panel_reads;
    return raw_only ? injected_error : next_version(static_cast<uint8_t*>(data));
}
esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t, int command, const void*, size_t size)
{
    assert(command == 1 && size == 0);
    return tx_error;
}
esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io)
{
    if (io == &dbi_token) { assert(dbi_live > 0); --dbi_live; }
    else { assert(io == &io_token && io_live > 0); --io_live; }
    return ESP_OK;
}
namespace m5::tab5 {
i2c_bus_handle_t m5tab5_get_sys_i2c_bus() { return &bus_token; }
i2c_master_bus_handle_t m5tab5_get_sys_i2c_master_bus_handle() { return &bus_token; }
static const m5tab5_variant_descriptor_t reference{M5TAB5_VARIANT_TAB5_LCD_ILI9881_TOUCH_GT911,
    "reference", "", nullptr, nullptr, nullptr, nullptr};
static const m5tab5_variant_descriptor_t st7121{M5TAB5_VARIANT_TAB5_LCD_ST7121_TOUCH_ST7121,
    "st7121", "", nullptr, nullptr, nullptr, nullptr};
static const m5tab5_variant_descriptor_t st7123{M5TAB5_VARIANT_TAB5_LCD_ST7123_TOUCH_ST7123,
    "st7123", "", nullptr, nullptr, nullptr, nullptr};
const m5tab5_variant_descriptor_t* m5tab5_get_reference_variant_descriptor() { return &reference; }
const m5tab5_variant_descriptor_t* m5tab5_get_lcd_st7121_touch_st7121_variant_descriptor() { return &st7121; }
const m5tab5_variant_descriptor_t* m5tab5_get_lcd_st7123_touch_st7123_variant_descriptor() { return &st7123; }
}

static void test_pullup_order_and_faults()
{
    setup();
    auto dev = device();
    low.regs[M5TAB5_PI4IO_REG_IO_DIR] = 0x7F;
    low.regs[M5TAB5_PI4IO_REG_OUT_HI_Z] = 0;
    low.regs[M5TAB5_PI4IO_REG_OUT_STATE] = 0x64;
    low.regs[M5TAB5_PI4IO_REG_PULL_SELECT] = 0xA5;
    const Registers before = low.regs;
    assert(m5tab5_extio_pi4ioe5v6408_set_pin_mode(&dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_4,
                                               M5TAB5_EXTIO_PI4IOE5V6408_PIN_INPUT_PULLUP) == ESP_OK);
    const auto sequence = writes();
    const std::array<uint8_t, 4> expected{0x0D, 0x0B, 0x07, 0x03};
    assert(sequence.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) assert(sequence[i].reg == expected[i]);
    assert(pulled_high(sequence[2].state) && pulled_high(sequence[3].state));
    assert_unrelated_preserved(before);
    assert_no_active_high();
    const size_t count = transaction_count;
    for (size_t failure = 1; failure <= count; ++failure) {
        low.regs = before; clear_trace(); fail_at = failure;
        assert(m5tab5_extio_pi4ioe5v6408_set_pin_mode(&dev, M5TAB5_EXTIO_PI4IOE5V6408_PIN_4,
                                                   M5TAB5_EXTIO_PI4IOE5V6408_PIN_INPUT_PULLUP) == injected_error);
        assert(transaction_count == failure && events.back().kind == 'F');
        assert_no_active_high();
    }
}
static void test_descriptor_init()
{
    setup();
    m5tab5_runtime_t runtime{};
    const auto* driver = m5tab5_get_extio_pi4ioe5v6408_driver();
    assert(driver->init(&runtime) == ESP_OK);
    assert(runtime.ioexpander_handle != nullptr && runtime.ioexpander_high_handle != nullptr);
    assert(low.regs[0x03] == 0x6F && low.regs[0x07] == 0x10 && low.regs[0x05] == 0x64);
    assert((low.regs[0x0B] & 0x10) != 0 && (low.regs[0x0D] & 0x10) != 0);
    assert(high.regs[0x03] == 0xBF && high.regs[0x07] == 0 && high.regs[0x05] == 0xA0);
    assert_no_active_high();
    const size_t count = transaction_count;
    for (size_t failure = 1; failure <= count; ++failure) {
        setup(); fail_at = failure; runtime = {};
        assert(driver->init(&runtime) == injected_error);
        assert(transaction_count == failure && events.back().kind == 'F');
        assert_no_active_high();
    }
}
static Registers reset_start()
{
    low.regs[0x03] = 0x6F; low.regs[0x07] = 0x10; low.regs[0x05] = 0x74;
    low.regs[0x0B] = 0xB9; low.regs[0x0D] = 0xD6;
    return low.regs;
}
static void test_reset_modes()
{
    for (auto variant : {M5TAB5_VARIANT_TAB5_LCD_ST7121_TOUCH_ST7121,
                        M5TAB5_VARIANT_TAB5_LCD_ST7123_TOUCH_ST7123, M5TAB5_VARIANT_AUTO,
                        M5TAB5_VARIANT_TAB5_LCD_ILI9881_TOUCH_GT911, M5TAB5_VARIANT_REFERENCE}) {
        setup(); auto dev = device(); const Registers before = reset_start();
        assert(m5tab5_display_reset_sequence(&dev, variant, delay_ms) == ESP_OK);
        assert(delays == std::vector<uint32_t>({100, 100}));
        assert_unrelated_preserved(before);
        const auto sequence = writes();
        assert(sequence.front().reg == 0x05 && (sequence.front().value & 0x10) == 0);
        assert(sequence[1].reg == 0x03 && sequence[2].reg == 0x07);
        assert(sequence[3].reg == 0x05 && (sequence[3].value & 0x30) == 0); // Both resets LOW.
        assert((low.regs[0x05] & 0x20) != 0); // TP_RST remains push-pull HIGH.
        assert((low.regs[0x03] & 0x20) != 0 && (low.regs[0x07] & 0x20) == 0);
        if (m5tab5_lcd_reset_uses_pullup(variant)) {
            assert_no_active_high();
            assert((low.regs[0x03] & 0x10) == 0 && (low.regs[0x07] & 0x10) != 0);
            assert((low.regs[0x05] & 0x10) == 0 && pulled_high(low.regs));
            assert(sequence.size() == 9);
        } else {
            assert(active_high(low.regs));
            assert(sequence.size() == 6);
        }
        const size_t count = transaction_count;
        for (size_t failure = 1; failure <= count; ++failure) {
            low.regs = before; clear_trace(); fail_at = failure;
            assert(m5tab5_display_reset_sequence(&dev, variant, delay_ms) == injected_error);
            assert(transaction_count == failure && events.back().kind == 'F');
            if (m5tab5_lcd_reset_uses_pullup(variant)) assert_no_active_high();
        }
    }
    setup(); auto dev = device();
    assert(m5tab5_display_reset_sequence(&dev, M5TAB5_VARIANT_AUTO, nullptr) == ESP_ERR_INVALID_ARG);
    assert(transaction_count == 0);

    // A stale legacy output-HIGH must be cleared before enabling TDDI reset.
    reset_start(); low.regs[0x03] |= 0x10; low.regs[0x07] &= 0xEF;
    assert(active_high(low.regs));
    assert(m5tab5_display_reset_sequence(&dev, M5TAB5_VARIANT_TAB5_LCD_ST7121_TOUCH_ST7121, delay_ms) == ESP_OK);
    assert_no_active_high();
}
static void test_probe_prerequisites()
{
    setup(); auto dev = device();
    // Patterned registers catch accidental whole-register overwrites. P4 is
    // initially high-Z even though its stale output latch contains HIGH.
    low.regs[0x03] = 0xC7; low.regs[0x07] = 0xF9; low.regs[0x05] = 0xD6;
    low.regs[0x0B] = 0x25; low.regs[0x0D] = 0xA5;
    const Registers before = low.regs;
    assert(m5tab5_prepare_display_probe(&dev) == ESP_OK);
    assert_unrelated_preserved(before); assert_no_active_high();
    assert((low.regs[0x03] & 0x30) == 0x20 && (low.regs[0x07] & 0x30) == 0x10);
    assert((low.regs[0x05] & 0x20) != 0 && pulled_high(low.regs));
    const size_t count = transaction_count;
    for (size_t failure = 1; failure <= count; ++failure) {
        low.regs = before; clear_trace(); fail_at = failure;
        assert(m5tab5_prepare_display_probe(&dev) == injected_error);
        assert(transaction_count == failure && events.back().kind == 'F');
        assert_unrelated_preserved(before); assert_no_active_high();
    }
}
static void test_actual_autodetect()
{
    setup(); gt911_ack = true;
    const Registers before = low.regs;
    assert(m5tab5_autodetect_variant_descriptor()->variant_id == M5TAB5_VARIANT_TAB5_LCD_ILI9881_TOUCH_GT911);
    assert_unrelated_preserved(before); assert_no_active_high(); assert_resources_released();
    assert(panel_reads == 0);

    setup(); versions = {{ESP_OK, 0}, {ESP_OK, 0xFF}, {ESP_OK, 1}};
    assert(m5tab5_autodetect_variant_descriptor()->variant_id == M5TAB5_VARIANT_TAB5_LCD_ST7121_TOUCH_ST7121);
    assert(panel_reads == 3 && raw_reads == 0 && version_pos == 3);
    assert(std::count(delays.begin(), delays.end(), 50U) == 2);
    assert(log_contains("attempt=3/3") && !log_contains("FALLBACK"));
    assert_no_active_high(); assert_resources_released();

    setup(); raw_only = true; versions = {{injected_error, 0}, {ESP_OK, 3}};
    assert(m5tab5_autodetect_variant_descriptor()->variant_id == M5TAB5_VARIANT_TAB5_LCD_ST7123_TOUCH_ST7123);
    assert(panel_reads == 2 && raw_reads == 2);
    assert(std::count(delays.begin(), delays.end(), 50U) == 1);
    assert(log_contains("path=raw-i2c") && !log_contains("FALLBACK"));
    assert_no_active_high(); assert_resources_released();

    setup(); versions = {{ESP_OK, 0x7F}, {ESP_OK, 0x7F}, {ESP_OK, 0x7F}};
    assert(m5tab5_autodetect_variant_descriptor()->variant_id == M5TAB5_VARIANT_TAB5_LCD_ST7123_TOUCH_ST7123);
    assert(panel_reads == 3 && raw_reads == 0 && version_pos == 3);
    assert(log_contains("FALLBACK ST7123 is unverified, NOT a detected panel"));
    assert_no_active_high(); assert_resources_released();

    setup(); raw_only = true;
    versions = {{injected_error, 0}, {injected_error, 0}, {injected_error, 0}};
    assert(m5tab5_autodetect_variant_descriptor()->variant_id == M5TAB5_VARIANT_TAB5_LCD_ST7123_TOUCH_ST7123);
    assert(panel_reads == 3 && raw_reads == 3 && version_pos == 3);
    assert(log_contains("FALLBACK") && log_contains("rc=1911"));
    assert_no_active_high(); assert_resources_released();

    setup(); tx_error = injected_error;
    assert(m5tab5_autodetect_variant_descriptor()->variant_id == M5TAB5_VARIANT_TAB5_LCD_ST7123_TOUCH_ST7123);
    assert(panel_reads == 0 && log_contains("DSI probe failed") && log_contains("FALLBACK"));
    assert_no_active_high(); assert_resources_released();
}
int main()
{
    test_pullup_order_and_faults();
    test_descriptor_init();
    test_reset_modes();
    test_probe_prerequisites();
    test_actual_autodetect();
    std::puts("tab5_display_reset: all production-code regression tests passed");
}
