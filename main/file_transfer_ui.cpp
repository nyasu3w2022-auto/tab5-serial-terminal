/*
 * file_transfer_ui.cpp — fixed, main-task-driven SD transfer overlay.
 * SPDX-License-Identifier: MIT
 *
 * LVGL callbacks only enqueue bounded requests. No callback calls the transfer,
 * transport, SD, NVS, terminal, or UI public API. Main consumes requests before
 * selecting its next RX route. All children have explicit dimensions and stay
 * with their original parent for their entire lifetime (no dropdown/autosize).
 */
#include "file_transfer_ui.h"
#include "file_transfer.h"
#include "display.h"
#include "serial_transport.h"
#include "terminal.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <inttypes.h>
#include <esp_timer.h>
#include "freertos/FreeRTOS.h"
#include "lvgl.h"
#include "lvgl_port.h"

extern "C" const lv_font_t lv_font_cjk_16;

namespace {
constexpr int OVERLAY_H = LVGL_H - STATUS_BAR_H;
constexpr int TOUCH_H = 56;
constexpr int LEFT_X = 24, RIGHT_X = 744, BODY_Y = 166;
constexpr int LEFT_W = 704, RIGHT_W = 512, BODY_H = 418;
constexpr int ROW_Y = 44, ROW_STEP = 60, PAGE_Y = 354;
constexpr int FOOTER_Y = 640;
constexpr int MODAL_W = 780, MODAL_H = 544;
constexpr int MODAL_X = (LVGL_W - MODAL_W) / 2;
constexpr int MODAL_Y = (OVERLAY_H - MODAL_H) / 2;
constexpr uint32_t REDRAW_MS = 250;
static_assert(LVGL_W == 1280 && LVGL_H == 720, "Transfer UI uses landscape coordinates");
static_assert(ROW_Y + (FT_PAGE_SIZE - 1) * ROW_STEP + TOUCH_H <= PAGE_Y,
              "Five rows must not overlap page buttons");
static_assert(PAGE_Y + TOUCH_H <= BODY_H, "Page buttons must fit");
static_assert(RIGHT_X + RIGHT_W <= LVGL_W && BODY_Y + BODY_H <= FOOTER_Y,
              "Body panels must fit");
static_assert(FOOTER_Y + TOUCH_H <= OVERLAY_H, "Keep the actual status bar uncovered");
static_assert(MODAL_Y >= 0 && MODAL_Y + MODAL_H <= OVERLAY_H,
              "Fixed child panel must fit the overlay");
static_assert(28 + 3 * 184 + 172 <= MODAL_W && 172 + 2 * 72 + TOUCH_H <= 454,
              "Numeric keypad must fit without touching footer");

// Immutable IDs are the only callback user data; no LVGL object pointers are
// carried across the task boundary. Cancel/close have reserved priority flags
// so an overflowing touch/key queue cannot prevent cancellation.
enum class action_t : uint8_t {
    DIRECTION, PROTOCOL, BLOCK, CRC, RATE, EXACT, AUTO_RECEIVE,
    ROW, PREVIOUS, NEXT, START, CLOSE, PEER_STOPPED,
    OPTION, MODAL_CANCEL, NUMBER, NUMBER_BACK, NUMBER_CLEAR, NUMBER_APPLY,
    KEY_ESCAPE, KEY_TAB, KEY_UP, KEY_DOWN, KEY_ENTER,
};
struct event_id_t { action_t action; unsigned arg; };
struct queued_event_t { action_t action; unsigned arg; };
constexpr size_t QUEUE_CAPACITY = 32;
static queued_event_t s_events[QUEUE_CAPACITY] = {};
static size_t s_head = 0, s_tail = 0, s_used = 0;
static bool s_escape_pending = false, s_close_pending = false;
static portMUX_TYPE s_queue_mux = portMUX_INITIALIZER_UNLOCKED;
static std::atomic<bool> s_open{false};
static std::atomic<bool> s_input_blocked{false};

static void enqueue(action_t action, unsigned arg = 0)
{
    portENTER_CRITICAL(&s_queue_mux);
    if (action == action_t::KEY_ESCAPE) s_escape_pending = true;
    else if (action == action_t::CLOSE) s_close_pending = true;
    else if (s_used < QUEUE_CAPACITY) {
        s_events[s_tail] = {action, arg};
        s_tail = (s_tail + 1) % QUEUE_CAPACITY;
        ++s_used;
    }
    portEXIT_CRITICAL(&s_queue_mux);
}
static void callback(lv_event_t *event)
{
    const event_id_t *id = static_cast<const event_id_t *>(lv_event_get_user_data(event));
    if (id) enqueue(id->action, id->arg);
}
static size_t take_events(queued_event_t *events)
{
    portENTER_CRITICAL(&s_queue_mux);
    const size_t count = s_used;
    for (size_t i = 0; i < count; ++i) {
        events[i] = s_events[s_head];
        s_head = (s_head + 1) % QUEUE_CAPACITY;
    }
    s_used = 0;
    size_t used = count;
    // Process cancellation after other queued events: Start + Esc in one poll
    // must cancel the pending Start rather than start after closing.
    if (s_escape_pending) events[used++] = {action_t::KEY_ESCAPE, 0};
    if (s_close_pending) events[used++] = {action_t::CLOSE, 0};
    s_escape_pending = s_close_pending = false;
    portEXIT_CRITICAL(&s_queue_mux);
    return used;
}
static void clear_events()
{
    portENTER_CRITICAL(&s_queue_mux);
    s_head = s_tail = s_used = 0;
    s_escape_pending = s_close_pending = false;
    portEXIT_CRITICAL(&s_queue_mux);
}

static const event_id_t DIRECTION_ID{action_t::DIRECTION, 0};
static const event_id_t PROTOCOL_ID{action_t::PROTOCOL, 0};
static const event_id_t BLOCK_ID{action_t::BLOCK, 0};
static const event_id_t CRC_ID{action_t::CRC, 0};
static const event_id_t RATE_ID{action_t::RATE, 0};
static const event_id_t EXACT_ID{action_t::EXACT, 0};
static const event_id_t AUTO_ID{action_t::AUTO_RECEIVE, 0};
static const event_id_t PREVIOUS_ID{action_t::PREVIOUS, 0};
static const event_id_t NEXT_ID{action_t::NEXT, 0};
static const event_id_t START_ID{action_t::START, 0};
static const event_id_t CLOSE_ID{action_t::CLOSE, 0};
static const event_id_t PEER_ID{action_t::PEER_STOPPED, 0};
static const event_id_t MODAL_CANCEL_ID{action_t::MODAL_CANCEL, 0};
static const event_id_t APPLY_ID{action_t::NUMBER_APPLY, 0};
static const event_id_t ROW_IDS[FT_PAGE_SIZE] = {
    {action_t::ROW, 0}, {action_t::ROW, 1}, {action_t::ROW, 2},
    {action_t::ROW, 3}, {action_t::ROW, 4},
};
static const event_id_t OPTION_IDS[4] = {
    {action_t::OPTION, 0}, {action_t::OPTION, 1},
    {action_t::OPTION, 2}, {action_t::OPTION, 3},
};
static const event_id_t NUMBER_IDS[12] = {
    {action_t::NUMBER, 1}, {action_t::NUMBER, 2}, {action_t::NUMBER, 3},
    {action_t::NUMBER_BACK, 0},
    {action_t::NUMBER, 4}, {action_t::NUMBER, 5}, {action_t::NUMBER, 6},
    {action_t::NUMBER_CLEAR, 0},
    {action_t::NUMBER, 7}, {action_t::NUMBER, 8}, {action_t::NUMBER, 9},
    {action_t::NUMBER, 0},
};
static const char *const NUMBER_TEXT[12] = {
    "1", "2", "3", "Backspace", "4", "5", "6", "Clear", "7", "8", "9", "0"
};

struct button_t { lv_obj_t *obj = nullptr; lv_obj_t *label = nullptr; };
static lv_obj_t *s_overlay = nullptr;
static lv_obj_t *s_title = nullptr, *s_connection = nullptr, *s_notice_label = nullptr;
static lv_obj_t *s_page_label = nullptr, *s_file_heading = nullptr, *s_options_heading = nullptr;
static lv_obj_t *s_original = nullptr, *s_final = nullptr, *s_temp = nullptr;
static lv_obj_t *s_bytes = nullptr, *s_total = nullptr, *s_speed = nullptr;
static lv_obj_t *s_retries = nullptr, *s_phase = nullptr, *s_help = nullptr;
static button_t s_direction, s_protocol, s_auto, s_block, s_crc, s_rate, s_exact;
static button_t s_previous, s_next, s_start, s_close, s_peer;
static button_t s_rows[FT_PAGE_SIZE];
static lv_obj_t *s_row_sizes[FT_PAGE_SIZE] = {};
static lv_obj_t *s_scrim = nullptr, *s_modal = nullptr, *s_modal_title = nullptr;
static lv_obj_t *s_number_value = nullptr, *s_number_hint = nullptr;
static button_t s_options[4], s_numbers[12], s_apply, s_modal_cancel;

enum class modal_t : uint8_t { NONE, PROTOCOL, RATE, EXACT };
enum class focus_t : uint8_t { FILE, DIRECTION, PROTOCOL, BLOCK, CRC, RATE, EXACT,
                               AUTO_RECEIVE, PREVIOUS, NEXT, START, CLOSE, COUNT };
static modal_t s_modal_mode = modal_t::NONE;
static focus_t s_focus = focus_t::FILE;
static unsigned s_option_focus = 0;
static char s_number[21] = {};
static ft_request_t s_request;
static ft_snapshot_t s_snapshot;
static ft_file_t s_files[FT_PAGE_SIZE];
static size_t s_count = 0, s_page = 0, s_requested_page = 0;
static int s_selected = -1;
static bool s_has_next = false, s_loading = false;
static bool s_started = false, s_start_pending = false, s_auto_value = false;
static char s_notice[192] = {};
static uint32_t s_last_redraw = 0;

static bool live_busy() { return s_snapshot.busy || s_snapshot.recovery || s_start_pending; }
static bool editable() { return !live_busy() && !s_started; }
static void notice(const char *text) { snprintf(s_notice, sizeof(s_notice), "%s", text ? text : ""); }
static void text(lv_obj_t *label, const char *value)
{
    if (label && strcmp(lv_label_get_text(label), value) != 0) lv_label_set_text(label, value);
}
static void visible(lv_obj_t *obj, bool show)
{
    if (!obj) return;
    const bool hidden = lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN);
    if (show && hidden) lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else if (!show && !hidden) lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}
static void state(lv_obj_t *obj, lv_state_t flag, bool enable)
{
    if (!obj || lv_obj_has_state(obj, flag) == enable) return;
    if (enable) lv_obj_add_state(obj, flag);
    else lv_obj_remove_state(obj, flag);
}
static void button_state(button_t &button, bool enabled, bool selected = false)
{
    state(button.obj, LV_STATE_DISABLED, !enabled);
    state(button.obj, LV_STATE_CHECKED, selected);
}
static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}
static lv_obj_t *label(lv_obj_t *parent, int x, int y, int w, int h,
                       const char *value = "", bool wrap = false)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h); // Explicit width AND height: never LV_SIZE_CONTENT.
    lv_label_set_long_mode(obj, wrap ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(obj, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(0xe8edf6), 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(obj, value);
    return obj;
}
static button_t button(lv_obj_t *parent, int x, int y, int w, int h,
                       const char *value, const event_id_t &id)
{
    button_t result;
    result.obj = lv_button_create(parent);
    lv_obj_set_pos(result.obj, x, y);
    lv_obj_set_size(result.obj, w, h);
    lv_obj_clear_flag(result.obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(result.obj, 0, 0);
    lv_obj_set_style_radius(result.obj, 8, 0);
    lv_obj_set_style_shadow_width(result.obj, 0, 0);
    lv_obj_set_style_border_width(result.obj, 2, 0);
    lv_obj_set_style_border_color(result.obj, lv_color_hex(0x5776a5), 0);
    lv_obj_set_style_bg_color(result.obj, lv_color_hex(0x293a56), 0);
    lv_obj_set_style_bg_color(result.obj, lv_color_hex(0x3d5c88), LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(result.obj, lv_color_hex(0x145f90), LV_STATE_CHECKED);
    lv_obj_set_style_border_color(result.obj, lv_color_hex(0x7edcff), LV_STATE_CHECKED);
    lv_obj_add_event_cb(result.obj, callback, LV_EVENT_CLICKED,
                        const_cast<event_id_t *>(&id));
    result.label = label(result.obj, 10, (h - 20) / 2, w - 20, 20, value);
    lv_obj_set_style_text_align(result.label, LV_TEXT_ALIGN_CENTER, 0);
    return result;
}
static void create_locked()
{
    s_overlay = box(lv_scr_act(), 0, 0, LVGL_W, OVERLAY_H, 0x141e30);
    lv_obj_t *title_bar = box(s_overlay, 0, 0, LVGL_W, 42, 0x165582);
    s_title = label(title_bar, 24, 12, LVGL_W - 48, 22,
                    "TAB5 - SD File Transfer  /TAB5-XFR  (Ctrl+Alt+T)");
    s_connection = label(s_overlay, 24, 50, LVGL_W - 48, 24);
    s_direction = button(s_overlay, 24, 96, 190, TOUCH_H, "Direction: Send", DIRECTION_ID);
    s_protocol = button(s_overlay, 230, 96, 242, TOUCH_H, "Protocol: ZMODEM", PROTOCOL_ID);
    s_auto = button(s_overlay, 850, 96, 406, TOUCH_H, "Auto Receive (ZMODEM): OFF", AUTO_ID);
    label(s_overlay, 490, 100, 338, 46, "Prepare the peer first.\nNo shell commands are sent.", true);

    lv_obj_t *files = box(s_overlay, LEFT_X, BODY_Y, LEFT_W, BODY_H, 0x1c2c43);
    s_file_heading = label(files, 16, 14, LEFT_W - 32, 22, "Send file (5 per page) - arrows / Enter");
    for (size_t i = 0; i < FT_PAGE_SIZE; ++i) {
        s_rows[i] = button(files, 16, ROW_Y + (int)i * ROW_STEP, LEFT_W - 32,
                           TOUCH_H, "", ROW_IDS[i]);
        lv_obj_set_pos(s_rows[i].label, 12, 18);
        lv_obj_set_size(s_rows[i].label, 460, 20);
        lv_obj_set_style_text_align(s_rows[i].label, LV_TEXT_ALIGN_LEFT, 0);
        s_row_sizes[i] = label(s_rows[i].obj, 478, 18, 180, 20);
        lv_obj_set_style_text_align(s_row_sizes[i], LV_TEXT_ALIGN_RIGHT, 0);
    }
    s_previous = button(files, 16, PAGE_Y, 172, TOUCH_H, "Previous", PREVIOUS_ID);
    s_page_label = label(files, 200, PAGE_Y + 18, 304, 20, "Page 1");
    lv_obj_set_style_text_align(s_page_label, LV_TEXT_ALIGN_CENTER, 0);
    s_next = button(files, 516, PAGE_Y, 172, TOUCH_H, "Next", NEXT_ID);

    lv_obj_t *options = box(s_overlay, RIGHT_X, BODY_Y, RIGHT_W, BODY_H, 0x202d42);
    s_options_heading = label(options, 16, 14, RIGHT_W - 32, 22, "Options / Progress");
    s_block = button(options, 16, 44, 232, TOUCH_H, "X block: 128", BLOCK_ID);
    s_crc = button(options, 264, 44, 232, TOUCH_H, "CRC: compatibility", CRC_ID);
    s_rate = button(options, 16, 44, 480, TOUCH_H, "Plain rate: unlimited", RATE_ID);
    s_exact = button(options, 16, 112, 480, TOUCH_H, "X exact bytes: unknown", EXACT_ID);
    label(options, 16, 182, 480, 24, "Receive: temporary -> safe final file (no overwrite)");
    s_original = label(options, 16, 216, 480, 20);
    s_final = label(options, 16, 240, 480, 20);
    s_temp = label(options, 16, 264, 480, 20);
    s_bytes = label(options, 16, 300, 480, 20);
    s_total = label(options, 16, 322, 480, 20);
    s_speed = label(options, 16, 344, 480, 20);
    s_retries = label(options, 16, 366, 480, 20);
    s_phase = label(options, 16, 388, 480, 20);

    s_notice_label = label(s_overlay, 24, 592, LVGL_W - 48, 42, "", true);
    lv_obj_set_style_text_color(s_notice_label, lv_color_hex(0xffdd9c), 0);
    s_start = button(s_overlay, 24, FOOTER_Y, 250, TOUCH_H, "Start", START_ID);
    s_close = button(s_overlay, 290, FOOTER_Y, 240, TOUCH_H, "Close", CLOSE_ID);
    s_peer = button(s_overlay, 550, FOOTER_Y, 430, TOUCH_H,
                    "Peer stopped: return", PEER_ID);
    s_help = label(s_overlay, 1000, FOOTER_Y + 4, 256, 48,
                   "Tab: focus / Enter: choose\nEsc: close or cancel", true);

    // Permanent overlay children created last. Only flags change on open/close.
    s_scrim = box(s_overlay, 0, 0, LVGL_W, OVERLAY_H, 0x000000);
    lv_obj_set_style_bg_opa(s_scrim, LV_OPA_50, 0);
    lv_obj_add_flag(s_scrim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_scrim, callback, LV_EVENT_CLICKED,
                        const_cast<event_id_t *>(&MODAL_CANCEL_ID));
    s_modal = box(s_overlay, MODAL_X, MODAL_Y, MODAL_W, MODAL_H, 0x202e49);
    lv_obj_add_flag(s_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_border_width(s_modal, 2, 0);
    lv_obj_set_style_border_color(s_modal, lv_color_hex(0x719edb), 0);
    s_modal_title = label(s_modal, 28, 20, MODAL_W - 56, 24);
    for (unsigned i = 0; i < 4; ++i)
        s_options[i] = button(s_modal, 28, 104 + (int)i * 72, MODAL_W - 56,
                              60, "", OPTION_IDS[i]);
    s_number_value = label(s_modal, 28, 66, MODAL_W - 56, 42);
    lv_obj_set_style_bg_color(s_number_value, lv_color_hex(0x112039), 0);
    lv_obj_set_style_bg_opa(s_number_value, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_number_value, 8, 0);
    s_number_hint = label(s_modal, 28, 122, MODAL_W - 56, 42, "", true);
    for (unsigned i = 0; i < 12; ++i)
        s_numbers[i] = button(s_modal, 28 + (int)(i % 4) * 184,
                              172 + (int)(i / 4) * 72, 172, TOUCH_H,
                              NUMBER_TEXT[i], NUMBER_IDS[i]);
    s_apply = button(s_modal, 28, 454, 348, 64, "Apply", APPLY_ID);
    s_modal_cancel = button(s_modal, 404, 454, 348, 64, "Cancel", MODAL_CANCEL_ID);
    visible(s_scrim, false);
    visible(s_modal, false);
}

static unsigned protocol_count() { return s_request.direction == ft_direction_t::SEND ? 4 : 3; }
static ft_protocol_t protocol_at(unsigned option)
{
    return static_cast<ft_protocol_t>(option +
        (s_request.direction == ft_direction_t::RECEIVE ? 1 : 0));
}
static unsigned current_protocol_index()
{
    return static_cast<unsigned>(s_request.protocol) -
        (s_request.direction == ft_direction_t::RECEIVE ? 1 : 0);
}
static void hide_modal() { s_modal_mode = modal_t::NONE; }
static void open_number(modal_t mode)
{
    s_modal_mode = mode;
    if (mode == modal_t::RATE) snprintf(s_number, sizeof(s_number), "%" PRIu32, s_request.plain_bytes_per_second);
    else if (s_request.expected_size_known) snprintf(s_number, sizeof(s_number), "%" PRIu64, s_request.expected_size);
    else s_number[0] = '\0';
}
static void number_append(unsigned digit)
{
    if (s_modal_mode != modal_t::RATE && s_modal_mode != modal_t::EXACT) return;
    const size_t len = strlen(s_number);
    if (digit <= 9 && len < 10) {
        s_number[len] = (char)('0' + digit);
        s_number[len + 1] = '\0';
    }
}
static bool number_parse(uint64_t maximum, uint64_t *value)
{
    uint64_t result = 0;
    for (const char *p = s_number; *p; ++p) {
        const unsigned digit = (unsigned)(*p - '0');
        if (digit > 9 || result > (maximum - digit) / 10) return false;
        result = result * 10 + digit;
    }
    *value = result;
    return true;
}
static void apply_number()
{
    if (s_modal_mode != modal_t::RATE && s_modal_mode != modal_t::EXACT) return;
    uint64_t value = 0;
    const uint64_t maximum = s_modal_mode == modal_t::RATE ? UINT32_MAX : FT_MAX_FILE_SIZE;
    if (!number_parse(maximum, &value)) {
        notice(s_modal_mode == modal_t::RATE ? "Rate exceeds 4294967295 B/s; edit the value."
                                           : "Exact size exceeds 2147483647 bytes; edit the value.");
        return;
    }
    if (s_modal_mode == modal_t::RATE) s_request.plain_bytes_per_second = (uint32_t)value;
    else {
        s_request.expected_size_known = s_number[0] != '\0';
        s_request.expected_size = value; // Empty = unknown, explicit 0 = exact empty file.
    }
    notice("Numeric value applied locally. No IME or remote input was used.");
    hide_modal();
}
static const char *phase_name(ft_phase_t phase)
{
    switch (phase) {
    case ft_phase_t::IDLE: return "Ready";
    case ft_phase_t::PREPARING: return "Preparing";
    case ft_phase_t::WAITING: return "Waiting for peer";
    case ft_phase_t::TRANSFERRING: return "Transferring";
    case ft_phase_t::SAVING: return "Saving / cleanup";
    case ft_phase_t::RECOVERY: return "Recovery: RX isolated";
    case ft_phase_t::COMPLETE: return "Complete";
    case ft_phase_t::FAILED: return "Failed / cancelled";
    }
    return "Unknown";
}
static void render_modal_locked()
{
    const bool open = s_modal_mode != modal_t::NONE;
    visible(s_scrim, open);
    visible(s_modal, open);
    if (!open) return;
    const bool picker = s_modal_mode == modal_t::PROTOCOL;
    for (unsigned i = 0; i < 4; ++i) {
        const bool show = picker && i < protocol_count();
        visible(s_options[i].obj, show);
        if (show) {
            text(s_options[i].label, ft_protocol_name(protocol_at(i)));
            button_state(s_options[i], true, i == s_option_focus);
        }
    }
    for (button_t &key : s_numbers) visible(key.obj, !picker);
    visible(s_number_value, !picker);
    visible(s_number_hint, !picker);
    visible(s_apply.obj, !picker);
    if (picker) text(s_modal_title, "Select protocol - arrows / Enter; Esc cancels");
    else {
        text(s_modal_title, s_modal_mode == modal_t::RATE ? "Plain send rate (B/s)"
                                                       : "XMODEM receive: optional exact bytes");
        text(s_number_value, s_number[0] ? s_number : "(empty)");
        text(s_number_hint, s_modal_mode == modal_t::RATE
             ? "0 or empty = unlimited. Type digits or use keypad. Enter = Apply."
             : "Empty = unknown (padding kept). 0 = exact empty file. Max 2147483647.");
    }
}
static void render_locked()
{
    if (!s_overlay) return;
    char buffer[384] = {};
    snprintf(buffer, sizeof(buffer), "Interface: %s   Baud: %" PRIu32 "   Status: %s",
             serial_transport_get_name(), serial_transport_get_baud_rate(), serial_transport_get_status());
    text(s_connection, buffer);
    const bool can_edit = editable();
    const bool send = s_request.direction == ft_direction_t::SEND;
    const bool xmodem = s_request.protocol == ft_protocol_t::XMODEM;
    snprintf(buffer, sizeof(buffer), "Direction: %s", send ? "Send" : "Receive");
    text(s_direction.label, buffer);
    snprintf(buffer, sizeof(buffer), "Protocol: %s", ft_protocol_name(s_request.protocol));
    text(s_protocol.label, buffer);
    snprintf(buffer, sizeof(buffer), "Auto Receive (ZMODEM): %s", s_auto_value ? "ON" : "OFF");
    text(s_auto.label, buffer);
    button_state(s_direction, can_edit, s_focus == focus_t::DIRECTION);
    button_state(s_protocol, can_edit, s_focus == focus_t::PROTOCOL);
    button_state(s_auto, can_edit, s_auto_value || s_focus == focus_t::AUTO_RECEIVE);
    visible(s_block.obj, xmodem && send);
    visible(s_crc.obj, xmodem && !send);
    // Two-value options toggle directly. Receive accepts 128 and 1K from peer;
    // send follows peer's CRC/checksum negotiation, so no misleading CRC knob.
    if (xmodem && !send) {
        // Preserve fixed position/size; receive CRC has its own permanent slot.
        text(s_crc.label, s_request.crc_only ? "CRC: only" : "CRC: compatibility");
    }
    text(s_block.label, s_request.block_1k ? "X block: 1K" : "X block: 128");
    button_state(s_block, can_edit, s_request.block_1k || s_focus == focus_t::BLOCK);
    button_state(s_crc, can_edit, s_request.crc_only || s_focus == focus_t::CRC);
    const bool plain = s_request.protocol == ft_protocol_t::PLAIN && send;
    visible(s_rate.obj, plain);
    visible(s_exact.obj, xmodem && !send);
    if (s_request.plain_bytes_per_second == 0) text(s_rate.label, "Plain rate: unlimited (0 B/s)");
    else {
        snprintf(buffer, sizeof(buffer), "Plain rate: %" PRIu32 " B/s", s_request.plain_bytes_per_second);
        text(s_rate.label, buffer);
    }
    if (!s_request.expected_size_known) text(s_exact.label, "X exact bytes: unknown (keep padding)");
    else {
        snprintf(buffer, sizeof(buffer), "X exact bytes: %" PRIu64, s_request.expected_size);
        text(s_exact.label, buffer);
    }
    button_state(s_rate, can_edit, s_focus == focus_t::RATE);
    button_state(s_exact, can_edit, s_focus == focus_t::EXACT);
    text(s_file_heading, !send ? "Receive folder: /TAB5-XFR (no file selection)"
                           : s_loading ? "Reading file page asynchronously..."
                                       : "Send file (5 per page) - arrows / Enter");
    for (size_t i = 0; i < FT_PAGE_SIZE; ++i) {
        const bool populated = send && !s_loading && i < s_count;
        text(s_rows[i].label, populated ? s_files[i].name : (i == 0 && send && !s_loading ? "(no files)" : ""));
        if (populated) snprintf(buffer, sizeof(buffer), "%" PRIu64 " B", s_files[i].size);
        else buffer[0] = '\0';
        text(s_row_sizes[i], buffer);
        button_state(s_rows[i], populated && can_edit, populated && (int)i == s_selected);
    }
    snprintf(buffer, sizeof(buffer), "Page %zu%s", s_page + 1, s_loading ? " (loading)" : "");
    text(s_page_label, buffer);
    button_state(s_previous, send && can_edit && !s_loading && s_page > 0, s_focus == focus_t::PREVIOUS);
    button_state(s_next, send && can_edit && !s_loading && s_has_next, s_focus == focus_t::NEXT);

    const bool progress = s_started || live_busy();
    const char *original = progress ? s_snapshot.original_name : s_request.filename;
    snprintf(buffer, sizeof(buffer), "Original: %s", original[0] ? original : (send ? "(select file)" : "(from peer)"));
    text(s_original, buffer);
    const char *final_name = progress ? s_snapshot.final_name :
        (s_request.protocol == ft_protocol_t::ZMODEM ? "peer name -> safe 8.3" : "DOWNxxxx.BIN (assigned at Start)");
    snprintf(buffer, sizeof(buffer), "Final: %s", send ? "(send keeps SD original)" : (final_name[0] ? final_name : "(pending)"));
    text(s_final, buffer);
    snprintf(buffer, sizeof(buffer), "Temp: %s", send ? "(none)" :
             progress ? (s_snapshot.temporary_path[0] ? s_snapshot.temporary_path : "(pending)")
                      : "RX-TEMP/... (assigned at Start)");
    text(s_temp, buffer);
    snprintf(buffer, sizeof(buffer), "Bytes: %" PRIu64, progress ? s_snapshot.transferred : 0ULL);
    text(s_bytes, buffer);
    if (progress && s_snapshot.total_known && s_snapshot.total > 0) {
        // An estimate may be exceeded. Do not clamp or imply exact known size.
        const double percent = (double)s_snapshot.transferred * 100.0 / (double)s_snapshot.total;
        snprintf(buffer, sizeof(buffer), "Total: %s%" PRIu64 " B  %.1f%%%s",
                 s_snapshot.total_estimate ? "~" : "", s_snapshot.total, percent,
                 s_snapshot.total_estimate ? " (estimate)" : "");
    } else if (progress && s_snapshot.total_known) snprintf(buffer, sizeof(buffer), "Total: 0 B (empty file)");
    else snprintf(buffer, sizeof(buffer), "Total: unknown (no percentage)");
    text(s_total, buffer);
    const uint64_t speed = progress && s_snapshot.elapsed_ms
        ? s_snapshot.transferred * 1000ULL / s_snapshot.elapsed_ms : 0;
    snprintf(buffer, sizeof(buffer), "Average: %" PRIu64 " B/s", speed);
    text(s_speed, buffer);
    snprintf(buffer, sizeof(buffer), "Retries: %" PRIu32 "%s", progress ? s_snapshot.retries : 0,
             progress && s_snapshot.saved ? "   SD file saved" : "");
    text(s_retries, buffer);
    snprintf(buffer, sizeof(buffer), "Phase: %s", s_start_pending ? "Start requested" :
             progress ? phase_name(s_snapshot.phase) : "Ready");
    text(s_phase, buffer);
    const char *message = s_notice[0] ? s_notice : progress ? s_snapshot.message :
        plain ? "Plain is send-only. Completion does not confirm peer storage; EOF sends no control character."
              : "Prepare the peer, choose options, then Start. No receive Finish; Esc requests cancellation.";
    text(s_notice_label, message);
    const bool start_enabled = can_edit && (!send || (!s_loading && s_selected >= 0 && s_request.filename[0]));
    button_state(s_start, start_enabled, s_focus == focus_t::START);
    text(s_start.label, s_started ? "Transfer result" : "Start");
    text(s_close.label, live_busy() ? "Cancel (Esc)" : "Close");
    button_state(s_close, true, s_focus == focus_t::CLOSE);
    visible(s_peer.obj, s_snapshot.recovery);
    button_state(s_peer, s_snapshot.recovery);
    text(s_help, s_snapshot.recovery ? "Stop the peer first.\nThen confirm explicitly."
                                   : "Tab: focus / Enter: choose\nEsc: close or cancel");
    render_modal_locked();
}

// Intents copied while LVGL is locked, executed only after unlocking. This
// separates UI request handling from main-owned start/NVS/transport boundaries.
struct intents_t {
    bool start = false, cancel = false, close = false, peer = false;
    bool page = false, set_auto = false, auto_value = false;
    size_t page_number = 0;
    ft_request_t request;
};
static void select_row(unsigned row)
{
    if (row >= s_count || s_loading || s_request.direction != ft_direction_t::SEND) return;
    s_selected = (int)row;
    snprintf(s_request.filename, sizeof(s_request.filename), "%s", s_files[row].name);
    s_focus = focus_t::FILE;
    notice("File selected. Prepare the peer before pressing Start.");
}
static bool focus_available(focus_t focus)
{
    const bool send = s_request.direction == ft_direction_t::SEND;
    const bool x = s_request.protocol == ft_protocol_t::XMODEM;
    if (s_started) return focus == focus_t::CLOSE;
    switch (focus) {
    case focus_t::FILE: return send && s_count > 0 && !s_loading;
    case focus_t::BLOCK: return send && x;
    case focus_t::CRC: case focus_t::EXACT: return !send && x;
    case focus_t::RATE: return send && s_request.protocol == ft_protocol_t::PLAIN;
    case focus_t::PREVIOUS: return send && !s_loading && s_page > 0;
    case focus_t::NEXT: return send && !s_loading && s_has_next;
    case focus_t::COUNT: return false;
    default: return true;
    }
}
static void next_focus()
{
    for (unsigned i = 0; i < (unsigned)focus_t::COUNT; ++i) {
        s_focus = static_cast<focus_t>(((unsigned)s_focus + 1) % (unsigned)focus_t::COUNT);
        if (focus_available(s_focus)) return;
    }
}
static action_t focused_action()
{
    switch (s_focus) {
    case focus_t::DIRECTION: return action_t::DIRECTION;
    case focus_t::PROTOCOL: return action_t::PROTOCOL;
    case focus_t::BLOCK: return action_t::BLOCK;
    case focus_t::CRC: return action_t::CRC;
    case focus_t::RATE: return action_t::RATE;
    case focus_t::EXACT: return action_t::EXACT;
    case focus_t::AUTO_RECEIVE: return action_t::AUTO_RECEIVE;
    case focus_t::PREVIOUS: return action_t::PREVIOUS;
    case focus_t::NEXT: return action_t::NEXT;
    case focus_t::START: return action_t::START;
    case focus_t::CLOSE: return action_t::CLOSE;
    default: return action_t::ROW;
    }
}
static void request_page(intents_t &intent, size_t page)
{
    s_requested_page = s_page = page;
    s_loading = true;
    s_count = 0;
    s_selected = -1;
    s_request.filename[0] = '\0';
    intent.page = true;
    intent.page_number = page;
    notice("Reading /TAB5-XFR; the worker closes its directory before publishing a page.");
}
static void process_event(queued_event_t event, intents_t &intent)
{
    action_t action = event.action;
    unsigned arg = event.arg;
    if (action == action_t::KEY_ESCAPE || action == action_t::CLOSE) {
        if (s_modal_mode != modal_t::NONE) { hide_modal(); return; }
        if (live_busy()) {
            // A start queued earlier in THIS poll has not acquired ownership.
            if (intent.start && !s_snapshot.busy && !s_snapshot.recovery) {
                intent.start = false;
                s_start_pending = false;
                intent.close = true;
            } else {
                intent.cancel = !s_snapshot.recovery;
                notice(s_snapshot.recovery ? "Stop the peer, then press 'Peer stopped: return'. Esc cannot confirm this."
                                          : "Cancel requested; waiting for worker cleanup. Do not remove the SD card.");
            }
        } else intent.close = true;
        return;
    }
    if (action == action_t::PEER_STOPPED) {
        if (s_snapshot.recovery) { intent.peer = true; notice("Peer-stop confirmation requested; waiting for cleanup."); }
        return;
    }
    if (live_busy() || intent.close) return; // Swallow every ordinary busy key/touch.
    if (s_modal_mode != modal_t::NONE) {
        if (action == action_t::MODAL_CANCEL) { hide_modal(); return; }
        if (s_modal_mode == modal_t::PROTOCOL) {
            if (action == action_t::KEY_UP) s_option_focus = (s_option_focus + protocol_count() - 1) % protocol_count();
            else if (action == action_t::KEY_DOWN || action == action_t::KEY_TAB)
                s_option_focus = (s_option_focus + 1) % protocol_count();
            else if (action == action_t::OPTION || action == action_t::KEY_ENTER) {
                if (action == action_t::KEY_ENTER) arg = s_option_focus;
                if (arg < protocol_count()) {
                    s_request.protocol = protocol_at(arg);
                    hide_modal();
                    notice("Protocol selected locally.");
                }
            }
        } else if (action == action_t::NUMBER) number_append(arg);
        else if (action == action_t::NUMBER_BACK) {
            const size_t len = strlen(s_number);
            if (len) s_number[len - 1] = '\0';
        } else if (action == action_t::NUMBER_CLEAR) s_number[0] = '\0';
        else if (action == action_t::NUMBER_APPLY || action == action_t::KEY_ENTER) apply_number();
        return;
    }
    if (action == action_t::KEY_TAB) { next_focus(); return; }
    if (action == action_t::KEY_ENTER) {
        action = focused_action();
        if (action == action_t::ROW) arg = s_selected >= 0 ? (unsigned)s_selected : 0;
        if (action == action_t::CLOSE) {
            process_event({action_t::CLOSE, 0}, intent);
            return;
        }
    }
    if (!editable()) return; // Keep final result unchanged until explicit Close.
    if (action == action_t::KEY_UP || action == action_t::KEY_DOWN) {
        if (s_count && !s_loading && s_request.direction == ft_direction_t::SEND) {
            int row = s_selected < 0 ? 0 : s_selected + (action == action_t::KEY_UP ? -1 : 1);
            if (row < 0) row = 0;
            if ((size_t)row >= s_count) row = (int)s_count - 1;
            select_row((unsigned)row);
        }
        return;
    }
    switch (action) {
    case action_t::DIRECTION:
        s_request.direction = s_request.direction == ft_direction_t::SEND ? ft_direction_t::RECEIVE : ft_direction_t::SEND;
        if (s_request.direction == ft_direction_t::RECEIVE && s_request.protocol == ft_protocol_t::PLAIN)
            s_request.protocol = ft_protocol_t::ZMODEM; // Model AND visible selection stay synchronized.
        s_focus = focus_t::DIRECTION;
        notice("Direction changed. Plain is available only for Send.");
        break;
    case action_t::PROTOCOL:
        s_modal_mode = modal_t::PROTOCOL;
        s_option_focus = current_protocol_index();
        break;
    case action_t::BLOCK:
        if (s_request.direction == ft_direction_t::SEND && s_request.protocol == ft_protocol_t::XMODEM)
            s_request.block_1k = !s_request.block_1k;
        break;
    case action_t::CRC:
        if (s_request.direction == ft_direction_t::RECEIVE && s_request.protocol == ft_protocol_t::XMODEM)
            s_request.crc_only = !s_request.crc_only;
        break;
    case action_t::RATE:
        if (s_request.direction == ft_direction_t::SEND && s_request.protocol == ft_protocol_t::PLAIN)
            open_number(modal_t::RATE);
        break;
    case action_t::EXACT:
        if (s_request.direction == ft_direction_t::RECEIVE && s_request.protocol == ft_protocol_t::XMODEM)
            open_number(modal_t::EXACT);
        break;
    case action_t::AUTO_RECEIVE:
        s_auto_value = !s_auto_value;
        intent.set_auto = true;
        intent.auto_value = s_auto_value;
        notice(s_auto_value ? "Auto ZMODEM receive enabled for normal terminal mode. Disable for untrusted peers."
                            : "Auto ZMODEM receive disabled.");
        break;
    case action_t::ROW: select_row(arg); break;
    case action_t::PREVIOUS:
        if (!s_loading && s_page > 0 && s_request.direction == ft_direction_t::SEND)
            request_page(intent, s_page - 1);
        break;
    case action_t::NEXT:
        if (!s_loading && s_has_next && s_request.direction == ft_direction_t::SEND)
            request_page(intent, s_page + 1);
        break;
    case action_t::START:
        if (s_request.direction == ft_direction_t::SEND &&
            (s_loading || s_selected < 0 || !s_request.filename[0])) {
            notice("Select an available send file first.");
            break;
        }
        // Re-check the invalid combination even if caller/UI state changed.
        if (s_request.direction == ft_direction_t::RECEIVE && s_request.protocol == ft_protocol_t::PLAIN)
            s_request.protocol = ft_protocol_t::ZMODEM;
        intent.request = s_request;
        if (s_request.direction == ft_direction_t::RECEIVE) intent.request.filename[0] = '\0';
        intent.start = true;
        s_start_pending = true;
        hide_modal();
        notice("Start requested at main-task ownership boundary.");
        break;
    default: break;
    }
}
static void destroy_from_main()
{
    // Caller has checked fresh busy/recovery state, not just a stale UI phase.
    lvgl_port_lock(0);
    if (s_overlay) lv_obj_delete(s_overlay);
    s_overlay = nullptr;
    s_scrim = s_modal = nullptr;
    s_open.store(false);
    s_input_blocked.store(false);
    s_modal_mode = modal_t::NONE;
    s_start_pending = false;
    clear_events();
    lvgl_port_unlock();
    term_mark_all_dirty();
    term_refresh_display();
    update_status_bar();
}
} // namespace

void file_transfer_ui_open()
{
    // All public methods run on main only. Fixed scratch storage avoids nesting
    // large frames when service auto-opens under the 3584-byte default stack.
    static ft_snapshot_t snapshot;
    file_transfer_get_snapshot(&snapshot); // No SD; never under LVGL lock.
    const bool auto_value = file_transfer_get_auto_receive();
    lvgl_port_lock(0);
    if (!s_overlay) {
        clear_events();
        s_request = ft_request_t{};
        s_snapshot = snapshot.busy || snapshot.recovery ? snapshot : ft_snapshot_t{};
        s_auto_value = auto_value;
        s_started = snapshot.busy || snapshot.recovery;
        s_start_pending = false;
        s_modal_mode = modal_t::NONE;
        s_focus = focus_t::FILE;
        s_page = s_requested_page = s_count = 0;
        s_has_next = false;
        s_selected = -1;
        s_notice[0] = '\0';
        if (s_started) {
            s_request.direction = snapshot.direction;
            s_request.protocol = snapshot.protocol;
            s_loading = false;
        } else {
            s_loading = true;
            notice("Reading /TAB5-XFR asynchronously...");
        }
        create_locked();
        s_open.store(true);
        s_input_blocked.store(live_busy());
        // service() issues the initial page request outside its LVGL lock.
        render_locked();
        s_last_redraw = (uint32_t)(esp_timer_get_time() / 1000);
    }
    lv_obj_move_foreground(s_overlay);
    lvgl_port_unlock();
}
void file_transfer_ui_close()
{
    if (s_open.load()) enqueue(action_t::CLOSE);
}
bool file_transfer_ui_is_open() { return s_open.load(); }

bool file_transfer_ui_handle_key(const char *name, bool ctrl, bool alt)
{
    if (!s_open.load()) return false;
    if (!name) return true;
    const bool escape = !ctrl && !alt &&
        (!strcasecmp(name, "esc") || !strcasecmp(name, "escape") || !strcmp(name, "\x1b"));
    if (escape) { enqueue(action_t::KEY_ESCAPE); return true; }
    // The service publishes the start-pending guard before calling start;
    // the controller also guards TX. No ordinary busy keys reach the peer.
    if (s_input_blocked.load()) return true;
    if (ctrl && alt && !strcasecmp(name, "t")) { enqueue(action_t::CLOSE); return true; }
    if (ctrl && !alt && !strcasecmp(name, "a")) { enqueue(action_t::NUMBER_CLEAR); return true; }
    if (ctrl || alt) return true;
    if (!strcasecmp(name, "tab") || !strcmp(name, "\t")) enqueue(action_t::KEY_TAB);
    else if (!strcasecmp(name, "up")) enqueue(action_t::KEY_UP);
    else if (!strcasecmp(name, "down")) enqueue(action_t::KEY_DOWN);
    else if (!strcasecmp(name, "left") || !strcasecmp(name, "pageup") || !strcasecmp(name, "pgup")) enqueue(action_t::PREVIOUS);
    else if (!strcasecmp(name, "right") || !strcasecmp(name, "pagedown") || !strcasecmp(name, "pgdn")) enqueue(action_t::NEXT);
    else if (!strcasecmp(name, "enter") || !strcasecmp(name, "return") || !strcmp(name, "\r") || !strcmp(name, "\n")) enqueue(action_t::KEY_ENTER);
    else if (!strcasecmp(name, "backspace") || !strcasecmp(name, "delete")) enqueue(action_t::NUMBER_BACK);
    else {
        // Raw ASCII only: no hidden IME. Also supports a bounded pasted digit string.
        for (size_t i = 0; name[i] && i < 10; ++i) {
            if (name[i] < '0' || name[i] > '9') break;
            enqueue(action_t::NUMBER, (unsigned)(name[i] - '0'));
        }
    }
    return true;
}
void file_transfer_ui_service()
{
    static bool initial_page_requested = false;
    static bool previously_open = false;
    static ft_snapshot_t snapshot;
    file_transfer_get_snapshot(&snapshot);
    if (!s_open.load() && (snapshot.busy || snapshot.recovery)) file_transfer_ui_open();
    if (!s_open.load()) { previously_open = false; initial_page_requested = false; return; }
    if (!previously_open) initial_page_requested = false;
    previously_open = true;

    static queued_event_t events[QUEUE_CAPACITY + 2];
    const size_t event_count = take_events(events);
    static intents_t intent;
    intent = intents_t{};
    lvgl_port_lock(0);
    if (s_started && s_snapshot.busy && !snapshot.busy) notice("");
    s_snapshot = snapshot;
    if (snapshot.busy || snapshot.recovery) {
        s_started = true;
        s_request.direction = snapshot.direction;
        s_request.protocol = snapshot.protocol;
        hide_modal();
    }
    if (!s_started && s_loading && !initial_page_requested) {
        intent.page = true;
        intent.page_number = s_requested_page;
        initial_page_requested = true;
    }
    for (size_t i = 0; i < event_count; ++i) process_event(events[i], intent);
    s_input_blocked.store(live_busy());
    lvgl_port_unlock();

    // These are the ONLY calls that request worker/controller work. In
    // particular start is not called by the callback or while holding LVGL.
    if (intent.cancel) file_transfer_cancel();
    if (intent.peer) file_transfer_confirm_peer_stopped();
    if (intent.set_auto) file_transfer_set_auto_receive(intent.auto_value);
    if (intent.page && !intent.close && !intent.start) file_transfer_request_page(intent.page_number);
    bool start_ok = false;
    if (intent.start && !intent.close) start_ok = file_transfer_start(intent.request);
    file_transfer_get_snapshot(&snapshot);
    const bool auto_value = file_transfer_get_auto_receive();

    // The worker publishes final labels immediately before retiring its busy
    // flag. Ownership is released by the controller/main service, not the UI.
    const bool controller_active = file_transfer_is_busy() || file_transfer_owns_serial();
    // Fixed five-entry snapshot. Worker owns directory enumeration and closes
    // DIR before publishing. take_page never touches SD or waits for enumeration.
    static ft_file_t files[FT_PAGE_SIZE];
    size_t count = FT_PAGE_SIZE, page = 0;
    bool has_next = false;
    static char page_error[192];
    page_error[0] = '\0';
    const bool have_page = file_transfer_take_page(files, &count, &has_next, &page,
                                                   page_error, sizeof(page_error));
    lvgl_port_lock(0);
    if (s_started && s_snapshot.busy && !snapshot.busy) notice("");
    s_snapshot = snapshot;
    s_auto_value = auto_value;
    if (intent.peer && !snapshot.recovery) notice("");
    if (intent.start) {
        s_start_pending = false;
        if (start_ok) { s_started = true; notice(""); }
        else notice(snapshot.message[0] ? snapshot.message : "Start was rejected; check SD, interface, or another operation.");
    }
    if (snapshot.busy || snapshot.recovery) {
        s_started = true;
        s_request.direction = snapshot.direction;
        s_request.protocol = snapshot.protocol;
    }
    if (have_page && !s_started && page == s_requested_page) {
        s_count = count <= FT_PAGE_SIZE ? count : FT_PAGE_SIZE;
        memcpy(s_files, files, s_count * sizeof(ft_file_t));
        // Defensive termination; never let worker strings walk label memory.
        for (size_t i = 0; i < s_count; ++i) s_files[i].name[sizeof(s_files[i].name) - 1] = '\0';
        s_page = page;
        s_has_next = has_next;
        s_loading = false;
        s_selected = -1;
        s_request.filename[0] = '\0';
        notice(page_error[0] ? page_error : s_count ? "Choose a file with touch or arrows / Enter."
                                                   : "No files in /TAB5-XFR. Receive is still available.");
    }
    s_input_blocked.store(live_busy());
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if ((uint32_t)(now - s_last_redraw) >= REDRAW_MS) {
        render_locked();
        s_last_redraw = now;
    }
    const bool safe_close = intent.close && !controller_active &&
                           !snapshot.busy && !snapshot.recovery && !s_start_pending;
    lvgl_port_unlock();
    if (safe_close) {
        destroy_from_main();
        previously_open = false;
        initial_page_requested = false;
    }
}
