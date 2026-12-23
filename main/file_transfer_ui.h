#pragma once
// SPDX-License-Identifier: MIT

// Main-task API. Call without holding the LVGL lock; functions lock internally.
// open() also attaches to an already-running (including auto-receive) transfer.
void file_transfer_ui_open();
// Request close before/after a transfer; while busy, request cancellation and
// KEEP the overlay until cleanup stops the worker, then require explicit Close.
void file_transfer_ui_close();
bool file_transfer_ui_is_open();
// Pass raw TAB5 key names/text BEFORE IME, scrollback and local shortcuts.
// True means consumed: every key is swallowed while open, including Ctrl+C.
// While busy only Esc requests cancel; recovery requires the explicit button.
bool file_transfer_ui_handle_key(const char *name, bool ctrl, bool alt);
// Poll from main, including when closed. Drains callback requests outside LVGL
// locks, starts transfers at the main/RX ownership boundary, and redraws only
// changed labels at <=4 Hz. Automatically opens for a busy/recovery snapshot.
// Must not be called by an LVGL callback. No SD/protocol waits occur under lock.
void file_transfer_ui_service();

// Integration:
// * Add file_transfer_ui.cpp to main/CMakeLists.txt (owner does this).
// * Ctrl+Alt+T opens the overlay; when open, route ALL keys above other hooks.
// * service() must run every main-loop iteration (or at least every 250 ms),
//   BEFORE choosing the next RX route; file_transfer_start() is invoked here.
// * While is_open(), gate terminal rendering / touch scrollback / visual bell
//   overlays, but continue normal terminal RX parsing until transfer owns RX.
// * Transfer controller/main owns IME preedit cancellation on successful start,
//   TX/RX/log ownership, recovery, and file_transfer_service(emit).
// * Auto receive eligibility excludes this and all other local overlays.
// * Close restores terminal with mark_all_dirty/refresh/status, without clearing
//   text/history. No display overlay-global setter exists in the baseline API.
