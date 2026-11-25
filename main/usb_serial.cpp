/*
 * usb_serial.cpp — USB Host CDC-ACM / VCP serial communication.
 *
 * SPDX-License-Identifier: MIT
 */

#include "usb_serial.h"
#include "serial_transport.h"
#include "terminal.h"   // for TERM_ROWS, TERM_COLS (window size notification)

#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <inttypes.h>
#include <atomic>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <freertos/event_groups.h>
#include <freertos/ringbuf.h>

// USB Host
#include "usb/usb_host.h"
#include "usb/cdc_acm_host.h"
#include "usb/vcp_ch34x.hpp"
#include "usb/vcp_cp210x.hpp"
#include "usb/vcp_ftdi.hpp"
#include "usb/vcp.hpp"
using namespace esp_usb;

// Keyboard
#include "m5_tab5_keyboard.h"

static const char *TAG = "usb_serial";

// ==============================================================
// Task Priorities
// ==============================================================
#define USB_HOST_PRIORITY   20
#define USB_CDC_PRIORITY    19
#define USB_VCP_PRIORITY    18

// ==============================================================
// USB State
// ==============================================================
static CdcAcmDevice *s_vcp_dev       = nullptr;
static std::atomic<bool> s_usb_connected{false};
static SemaphoreHandle_t s_dev_mutex = nullptr;
static uint32_t      s_baud_rate     = 115200;

// USB host infrastructure is retained after a USB → Port A switch, but
// device enumeration/opening runs only while this transport is selected.
static volatile bool s_usb_enabled = false;
static volatile bool s_usb_infrastructure_ready = false;
static bool          s_vcp_task_started = false;

// ==============================================================
// Queues / Semaphores / Event Groups
// ==============================================================

// All transports feed this shared byte buffer.  A Sixel image can arrive as a
// sustained USB stream much faster than the single main task can decode it.
// Keep the large normal case in PSRAM, which is plentiful on TAB5 and avoids
// competing with USB/LVGL internal RAM.  The internal-RAM fallback preserves
// ordinary serial-terminal operation should PSRAM be unavailable.
#define USB_RX_RINGBUF_SIZE_PSRAM     (256U * 1024U)
#define USB_RX_RINGBUF_SIZE_FALLBACK  (16U * 1024U)
static RingbufHandle_t   s_usb_rx_ringbuf   = NULL;
static size_t            s_usb_rx_ringbuf_size = 0;
static QueueHandle_t     s_screen_log_queue = NULL;
static QueueHandle_t     s_key_queue        = NULL;
static SemaphoreHandle_t s_dev_present_sem  = NULL;
static SemaphoreHandle_t s_usb_ready_sem    = NULL;
static size_t            s_usb_rx_dropped_since_report = 0;
static size_t            s_usb_rx_overflow_pending = 0;
static TickType_t        s_usb_rx_last_drop_report_tick = 0;
static bool              s_usb_rx_overflow_reported = false;
static portMUX_TYPE      s_usb_rx_overflow_mux = portMUX_INITIALIZER_UNLOCKED;

// VID/PID of the most recently detected USB device (set by enum_filter_cb)
static volatile uint16_t s_dev_vid = 0;
static volatile uint16_t s_dev_pid = 0;

// Event group bits
#define USB_DEV_DISCONNECTED_BIT  BIT0
static EventGroupHandle_t s_usb_event_group = NULL;

// The VCP task waits for usb_lib_task's host-install notification internally.

// ==============================================================
// Public Accessors
// ==============================================================

bool usb_is_connected(void)    { return s_usb_connected; }
uint32_t usb_get_baud_rate(void) { return s_baud_rate; }

void usb_set_baud_rate(uint32_t baud)
{
    s_baud_rate = baud;
    if (!s_dev_mutex) return;
    xSemaphoreTake(s_dev_mutex, portMAX_DELAY);
    if (s_usb_connected && s_vcp_dev) {
        cdc_acm_line_coding_t lc = {
            .dwDTERate   = baud,
            .bCharFormat = 0,
            .bParityType = 0,
            .bDataBits   = 8,
        };
        s_vcp_dev->line_coding_set(&lc);
    }
    xSemaphoreGive(s_dev_mutex);
}

esp_err_t usb_tx(const uint8_t *data, size_t len)
{
    if (!s_dev_mutex || xSemaphoreTake(s_dev_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    const esp_err_t result = (!s_usb_connected || !s_vcp_dev)
        ? ESP_ERR_INVALID_STATE : s_vcp_dev->tx_blocking((uint8_t *)data, len, 1000);
    xSemaphoreGive(s_dev_mutex);
    return result;
}

RingbufHandle_t usb_get_rx_ringbuf(void)        { return s_usb_rx_ringbuf; }
QueueHandle_t   usb_get_screen_log_queue(void)  { return s_screen_log_queue; }
QueueHandle_t   usb_get_key_queue(void)         { return s_key_queue; }

size_t usb_take_rx_overflow_bytes(void)
{
    portENTER_CRITICAL(&s_usb_rx_overflow_mux);
    const size_t dropped = s_usb_rx_overflow_pending;
    s_usb_rx_overflow_pending = 0;
    portEXIT_CRITICAL(&s_usb_rx_overflow_mux);
    return dropped;
}

void usb_record_rx_overflow(size_t bytes)
{
    portENTER_CRITICAL(&s_usb_rx_overflow_mux);
    s_usb_rx_overflow_pending += bytes;
    portEXIT_CRITICAL(&s_usb_rx_overflow_mux);
}

// ==============================================================
// Screen Log Helper
// ==============================================================

void screen_log(const char *fmt, ...)
{
    if (s_screen_log_queue == NULL) return;
    screen_log_msg_t m = {};
    va_list args;
    va_start(args, fmt);
    vsnprintf(m.msg, sizeof(m.msg), fmt, args);
    va_end(args);
    xQueueSend(s_screen_log_queue, &m, 0);
}

// ==============================================================
// Keyboard Event Callback
// ==============================================================

void keyboard_event_cb(m5_tab5_key_event_t event, void *arg)
{
    if (event.type == M5_TAB5_KB_MODE_STRING && event.str_len > 0) {
        key_event_msg_t msg = {};
        msg.modifier = event.str_modifier;
        size_t copy_len = event.str_len < (sizeof(msg.str) - 1)
                          ? event.str_len : (sizeof(msg.str) - 1);
        memcpy(msg.str, event.str_data, copy_len);
        msg.str[copy_len] = '\0';
        if (s_key_queue != NULL) {
            xQueueSend(s_key_queue, &msg, 0);
        }
    }
}

// ==============================================================
// USB VCP Callbacks
// ==============================================================

static bool usb_rx_cb(const uint8_t *data, size_t data_len, void *arg)
{
    if (s_usb_rx_ringbuf == NULL || data_len == 0) return true;
    // Timeout=0: never block in the USB host callback.
    BaseType_t sent = xRingbufferSend(s_usb_rx_ringbuf, data, data_len, 0);
    if (sent != pdTRUE) {
        serial_transport_notify_rx_error();
        // Logging every rejected USB packet makes the receiver even slower and
        // hides the useful diagnosis. Report a cumulative count at most once
        // per second; the larger PSRAM buffer should make this exceptional.
        portENTER_CRITICAL(&s_usb_rx_overflow_mux);
        s_usb_rx_dropped_since_report += data_len;
        s_usb_rx_overflow_pending += data_len;
        portEXIT_CRITICAL(&s_usb_rx_overflow_mux);
        const TickType_t now = xTaskGetTickCount();
        if (!s_usb_rx_overflow_reported ||
            (TickType_t)(now - s_usb_rx_last_drop_report_tick) >= pdMS_TO_TICKS(1000)) {
            ESP_LOGW(TAG, "USB RX ringbuf overflow: dropped %u bytes in the last interval (capacity=%u)",
                     (unsigned)s_usb_rx_dropped_since_report,
                     (unsigned)s_usb_rx_ringbuf_size);
            s_usb_rx_dropped_since_report = 0;
            s_usb_rx_last_drop_report_tick = now;
            s_usb_rx_overflow_reported = true;
        }
    }
    return true;
}

static void usb_event_cb(const cdc_acm_host_dev_event_data_t *event, void *user_ctx)
{
    switch (event->type) {
    case CDC_ACM_HOST_DEVICE_DISCONNECTED:
        ESP_LOGI(TAG, "CDC device disconnected");
        s_usb_connected = false;
        serial_transport_notify_connection_change();
        if (s_usb_event_group) {
            xEventGroupSetBits(s_usb_event_group, USB_DEV_DISCONNECTED_BIT);
        }
        break;
    case CDC_ACM_HOST_ERROR:
        // An error during transfer must not be silently reported as success.
        serial_transport_notify_rx_error();
        ESP_LOGD(TAG, "CDC error %d", event->data.error);
        break;
    case CDC_ACM_HOST_SERIAL_STATE:
        ESP_LOGD(TAG, "CDC serial state: 0x%02X", event->data.serial_state.val);
        break;
    default:
        break;
    }
}

// ==============================================================
// new_dev_cb: called from USB Host context when a device appears
// NOTE: Cannot open CDC device here; must signal vcp_task instead.
// ==============================================================

static void usb_new_dev_cb(usb_device_handle_t usb_dev)
{
    if (s_dev_present_sem) {
        xSemaphoreGive(s_dev_present_sem);
    }
}

// ==============================================================
// Enumeration Filter Callback
// ==============================================================

#define RPI_G_SERIAL_VID  0x0525u
#define RPI_G_SERIAL_PID  0xa4a7u

static bool usb_enum_filter_cb(const usb_device_desc_t *dev_desc,
                               uint8_t *bConfigurationValue)
{
    uint16_t vid = dev_desc->idVendor;
    uint16_t pid = dev_desc->idProduct;

    s_dev_vid = vid;
    s_dev_pid = pid;

    if (vid == RPI_G_SERIAL_VID && pid == RPI_G_SERIAL_PID) {
        *bConfigurationValue = 2;
        ESP_LOGI(TAG, "enum_filter: Raspberry Pi g_serial detected (VID=%04x PID=%04x), selecting config #2",
                 vid, pid);
    } else {
        ESP_LOGD(TAG, "enum_filter: VID=%04x PID=%04x bNumConfigs=%d, using default config #%d",
                 vid, pid, dev_desc->bNumConfigurations, *bConfigurationValue);
    }
    return true;
}

// ==============================================================
// USB Host Library Task (daemon)
// ==============================================================

static void usb_lib_task(void *arg)
{
    TaskHandle_t notify_target = (TaskHandle_t)arg;
    ESP_LOGI(TAG, "USB lib task started");

    const usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags     = ESP_INTR_FLAG_LOWMED,
        .enum_filter_cb = usb_enum_filter_cb,
    };
    esp_err_t err = usb_host_install(&host_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb_host_install failed: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "USB host installed");

    if (notify_target) {
        xTaskNotifyGive(notify_target);
    }

    // Run forever: never call usb_host_uninstall().
    while (1) {
        uint32_t event_flags;
        usb_host_lib_handle_events(portMAX_DELAY, &event_flags);

        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            ESP_LOGI(TAG, "USB lib: no clients, freeing devices");
            usb_host_device_free_all();
        }
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) {
            ESP_LOGI(TAG, "USB lib: all devices free, waiting for next connection");
        }
    }
}

// ==============================================================
// VCP Connection Task
// ==============================================================

// Known VCP VIDs: FTDI=0x0403, CP210x=0x10C4, CH34x=0x1A86
static const uint16_t VCP_VIDS[] = {0x0403u, 0x10C4u, 0x1A86u};
static const int      VCP_VIDS_COUNT = (int)(sizeof(VCP_VIDS) / sizeof(VCP_VIDS[0]));

static void vcp_task(void *arg)
{
    screen_log("[USB] Starting USB host...\r\n");
    ESP_LOGI(TAG, "Starting USB host lib task");

    xEventGroupClearBits(s_usb_event_group, USB_DEV_DISCONNECTED_BIT);

    xTaskCreate(usb_lib_task, "usb_lib", 4096,
                xTaskGetCurrentTaskHandle(),
                USB_HOST_PRIORITY, NULL);

    // Wait for USB host to be installed (timeout 5s)
    uint32_t notified = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
    if (notified == 0) {
        screen_log("[USB] Host init timeout! Rebooting...\r\n");
        ESP_LOGE(TAG, "USB host init timeout, rebooting");
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    }

    // ---- Install CDC-ACM driver ----
    const cdc_acm_host_driver_config_t driver_config = {
        .driver_task_stack_size = 4096,
        .driver_task_priority   = USB_CDC_PRIORITY,
        .xCoreID                = 0,
        .new_dev_cb             = usb_new_dev_cb,
    };
    esp_err_t err = cdc_acm_host_install(&driver_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cdc_acm_host_install failed: %s", esp_err_to_name(err));
        screen_log("[USB] CDC driver install failed!\r\n");
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    }

    // ---- Register VCP drivers (FTDI, CP210x, CH34x) ----
    VCP::register_driver<FT23x>();
    VCP::register_driver<CP210x>();
    VCP::register_driver<CH34x>();
    ESP_LOGI(TAG, "VCP drivers registered");

    // Notify callers that the USB host and CDC/VCP drivers are ready.
    s_usb_infrastructure_ready = true;
    if (s_usb_ready_sem) {
        xSemaphoreGive(s_usb_ready_sem);
    }

    // ---- Connection loop ----
    while (1) {
        // Keep the installed USB host dormant while Port A is selected.
        if (!s_usb_enabled) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        screen_log("[USB] Waiting for device...\r\n");
        ESP_LOGI(TAG, "Waiting for USB device...");

        BaseType_t sem_taken = xSemaphoreTake(s_dev_present_sem, pdMS_TO_TICKS(3000));
        if (sem_taken != pdTRUE || !s_usb_enabled) {
            continue;
        }

        vTaskDelay(pdMS_TO_TICKS(200));
        if (!s_usb_enabled) continue;

        // Drain extra semaphore counts
        while (xSemaphoreTake(s_dev_present_sem, 0) == pdTRUE) {}

        xEventGroupClearBits(s_usb_event_group, USB_DEV_DISCONNECTED_BIT);

        uint16_t dev_vid = s_dev_vid;
        uint16_t dev_pid = s_dev_pid;
        ESP_LOGI(TAG, "Opening device VID=%04x PID=%04x", dev_vid, dev_pid);
        (void)dev_pid;

        bool is_known_vcp_vid = false;
        for (int i = 0; i < VCP_VIDS_COUNT; i++) {
            if (dev_vid == VCP_VIDS[i]) { is_known_vcp_vid = true; break; }
        }

        CdcAcmDevice *dev = nullptr;
        bool is_vcp = false;

        if (is_known_vcp_vid) {
            cdc_acm_host_device_config_t vcp_cfg = {};
            vcp_cfg.connection_timeout_ms = 100;
            vcp_cfg.out_buffer_size       = 512;
            vcp_cfg.in_buffer_size        = 512;
            vcp_cfg.event_cb              = usb_event_cb;
            vcp_cfg.data_cb               = usb_rx_cb;
            vcp_cfg.user_arg              = NULL;

            CdcAcmDevice *vcp_dev = VCP::open(&vcp_cfg);
            if (vcp_dev != nullptr) {
                dev    = vcp_dev;
                is_vcp = true;
                ESP_LOGI(TAG, "VCP device opened (FTDI/CP210x/CH34x)");
            }
        } else {
            ESP_LOGI(TAG, "VID=%04x not a known VCP vendor, trying standard CDC-ACM", dev_vid);
        }

        if (dev == nullptr) {
            cdc_acm_host_open_config_t cdc_cfg = {};
            cdc_cfg.vid                   = CDC_HOST_ANY_VID;
            cdc_cfg.pid                   = CDC_HOST_ANY_PID;
            cdc_cfg.interface_idx         = 0;
            cdc_cfg.dev_addr              = CDC_HOST_ANY_DEV_ADDR;
            cdc_cfg.connection_timeout_ms = 1000;
            cdc_cfg.out_buffer_size       = 512;
            cdc_cfg.in_buffer_size        = 512;
            cdc_cfg.event_cb              = usb_event_cb;
            cdc_cfg.data_cb               = usb_rx_cb;
            cdc_cfg.user_arg              = NULL;

            CdcAcmDevice *cdc_dev = new CdcAcmDevice();
            err = cdc_dev->open(&cdc_cfg);
            if (err == ESP_OK) {
                dev = cdc_dev;
                ESP_LOGI(TAG, "Standard CDC-ACM device opened");
            } else {
                ESP_LOGE(TAG, "CDC-ACM open failed: %s", esp_err_to_name(err));
                delete cdc_dev;
            }
        }

        if (dev == nullptr) {
            if (s_usb_enabled) {
                screen_log("[USB] Open failed, retrying...\r\n");
                vTaskDelay(pdMS_TO_TICKS(500));
            }
            continue;
        }

        // Selection may have changed while the CDC/VCP open call was running.
        if (!s_usb_enabled) {
            delete dev;
            continue;
        }

        if (is_vcp) {
            cdc_acm_line_coding_t line_coding = {
                .dwDTERate   = s_baud_rate,
                .bCharFormat = 0,
                .bParityType = 0,
                .bDataBits   = 8,
            };
            err = dev->line_coding_set(&line_coding);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "line_coding_set: %s (ignored)", esp_err_to_name(err));
            }
            err = dev->set_control_line_state(true, false);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "set_control_line_state: %s (ignored)", esp_err_to_name(err));
            }
        }

        xSemaphoreTake(s_dev_mutex, portMAX_DELAY);
        s_vcp_dev = dev;
        s_usb_connected = true;
        serial_transport_notify_connection_change();
        xSemaphoreGive(s_dev_mutex);
        screen_log("[USB] Connected! Baud:%" PRIu32 " %s\r\n",
                   s_baud_rate, is_vcp ? "(VCP)" : "(CDC)");
        ESP_LOGI(TAG, "USB connected, baud=%" PRIu32 " %s",
                 s_baud_rate, is_vcp ? "(VCP)" : "(CDC)");

        // The common TX gate also covers initial connection notifications.
        // Never inject this terminal sequence into a running file transfer.
        serial_transport_send_window_size();

        // Wake on disconnect or on a USB → Port A transport switch.
        while (s_usb_enabled) {
            EventBits_t bits = xEventGroupWaitBits(s_usb_event_group,
                                                    USB_DEV_DISCONNECTED_BIT,
                                                    pdTRUE, pdFALSE,
                                                    pdMS_TO_TICKS(250));
            if (bits & USB_DEV_DISCONNECTED_BIT) break;
        }

        // Wait for in-flight TX/line-coding operations before destroying dev.
        xSemaphoreTake(s_dev_mutex, portMAX_DELAY);
        s_vcp_dev = nullptr;
        s_usb_connected = false;
        serial_transport_notify_connection_change();
        xSemaphoreGive(s_dev_mutex);
        delete dev;
        if (s_usb_enabled) {
            screen_log("[USB] Disconnected.\r\n");
            ESP_LOGI(TAG, "USB device closed");
            vTaskDelay(pdMS_TO_TICKS(500));
        } else {
            ESP_LOGI(TAG, "USB device closed after transport switch");
        }
    }
}

// ==============================================================
// Public Initialization
// ==============================================================

void usb_init(void)
{
    s_dev_mutex = xSemaphoreCreateMutex();
    if (!s_dev_mutex) { ESP_LOGE(TAG, "USB device mutex allocation failed"); esp_restart(); }
    s_key_queue        = xQueueCreate(32, sizeof(key_event_msg_t));
    s_usb_rx_ringbuf = xRingbufferCreateWithCaps(USB_RX_RINGBUF_SIZE_PSRAM,
                                                  RINGBUF_TYPE_BYTEBUF,
                                                  MALLOC_CAP_SPIRAM);
    if (s_usb_rx_ringbuf != NULL) {
        s_usb_rx_ringbuf_size = USB_RX_RINGBUF_SIZE_PSRAM;
        ESP_LOGI(TAG, "Shared RX ring buffer: %u bytes in PSRAM",
                 (unsigned)s_usb_rx_ringbuf_size);
    } else {
        // Do not make Sixel's optional PSRAM feature prevent ordinary serial
        // use on a board where PSRAM allocation unexpectedly fails.
        s_usb_rx_ringbuf = xRingbufferCreate(USB_RX_RINGBUF_SIZE_FALLBACK,
                                              RINGBUF_TYPE_BYTEBUF);
        s_usb_rx_ringbuf_size = USB_RX_RINGBUF_SIZE_FALLBACK;
        ESP_LOGW(TAG, "PSRAM RX ring allocation failed; using %u-byte internal fallback",
                 (unsigned)s_usb_rx_ringbuf_size);
    }
    if (s_usb_rx_ringbuf == NULL) {
        ESP_LOGE(TAG, "Failed to create shared RX ring buffer (OOM?), rebooting");
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    }
    s_screen_log_queue = xQueueCreate(32, sizeof(screen_log_msg_t));
    s_usb_event_group  = xEventGroupCreate();
    s_dev_present_sem  = xSemaphoreCreateCounting(8, 0);
    s_usb_ready_sem    = xSemaphoreCreateBinary();
}

esp_err_t usb_start_vcp_task(void)
{
    s_usb_enabled = true;

    if (s_vcp_task_started) {
        // If a USB serial device remained plugged in while Port A was selected,
        // there may be no new attach event when USB is re-enabled. Kick the
        // connection loop once so it retries an open against any present device.
        if (s_dev_present_sem) {
            xSemaphoreGive(s_dev_present_sem);
        }
        ESP_LOGI(TAG, "USB transport re-enabled");
        return ESP_OK;
    }

    s_vcp_task_started = true;
    BaseType_t ok = xTaskCreate(vcp_task, "vcp_task", 8192, NULL,
                                USB_VCP_PRIORITY, NULL);
    if (ok != pdPASS) {
        s_vcp_task_started = false;
        s_usb_enabled = false;
        ESP_LOGE(TAG, "Failed to create VCP task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void usb_stop_vcp_task(void)
{
    if (!s_vcp_task_started) return;

    s_usb_enabled = false;
    // Wake any wait for a device disconnect so the current device is closed.
    if (s_usb_event_group) {
        xEventGroupSetBits(s_usb_event_group, USB_DEV_DISCONNECTED_BIT);
    }
    ESP_LOGI(TAG, "USB transport disabled");
}

bool usb_wait_ready(uint32_t timeout_ms)
{
    if (s_usb_infrastructure_ready) return true;
    if (s_usb_ready_sem == NULL) return false;

    return xSemaphoreTake(s_usb_ready_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}
