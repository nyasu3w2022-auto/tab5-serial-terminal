#!/usr/bin/env python3
"""Host-test the real transfer UI with a deterministic, fixed-size LVGL fake.
No ESP hardware, SDK modification, or worker/SD access is needed. All generated
headers/executables live in a TemporaryDirectory outside the repository.
Run: python3 tests/file_transfer_ui_host_test.py
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
LVGL = r'''
#pragma once
#include <cstdint>
#include <string>
#include <vector>
struct lv_font_t {};
struct lv_obj_t {
 lv_obj_t *parent=nullptr; int x=0,y=0,w=0,h=0;
 unsigned flags=0, state=0, long_mode=0; std::string value;
 void (*cb)(struct lv_event_t*)=nullptr; void *user=nullptr;
};
struct lv_event_t {void *user;};
using lv_state_t=unsigned;
using lv_color_t=unsigned;
using lv_obj_flag_t=unsigned;
constexpr unsigned LV_OBJ_FLAG_HIDDEN=1,LV_OBJ_FLAG_SCROLLABLE=2,LV_OBJ_FLAG_CLICKABLE=4;
constexpr unsigned LV_STATE_DISABLED=1,LV_STATE_CHECKED=2,LV_STATE_PRESSED=4;
constexpr unsigned LV_OPA_COVER=255,LV_OPA_50=128,LV_LABEL_LONG_WRAP=1,LV_LABEL_LONG_DOT=2;
constexpr unsigned LV_TEXT_ALIGN_CENTER=1,LV_TEXT_ALIGN_LEFT=2,LV_TEXT_ALIGN_RIGHT=3,LV_EVENT_CLICKED=1;
inline std::vector<lv_obj_t*> objects;
inline int label_writes=0;
inline lv_obj_t screen;
inline lv_obj_t *lv_scr_act(){return &screen;}
inline lv_obj_t *lv_obj_create(lv_obj_t *p){auto*o=new lv_obj_t;o->parent=p;objects.push_back(o);return o;}
inline lv_obj_t *lv_label_create(lv_obj_t*p){return lv_obj_create(p);}
inline lv_obj_t *lv_button_create(lv_obj_t*p){return lv_obj_create(p);}
inline void lv_obj_set_pos(lv_obj_t*o,int x,int y){o->x=x;o->y=y;}
inline void lv_obj_set_size(lv_obj_t*o,int w,int h){o->w=w;o->h=h;}
inline void lv_obj_add_flag(lv_obj_t*o,unsigned f){o->flags|=f;}
inline void lv_obj_remove_flag(lv_obj_t*o,unsigned f){o->flags&=~f;}
inline void lv_obj_clear_flag(lv_obj_t*o,unsigned f){lv_obj_remove_flag(o,f);}
inline bool lv_obj_has_flag(lv_obj_t*o,unsigned f){return (o->flags&f)!=0;}
inline void lv_obj_add_state(lv_obj_t*o,unsigned f){o->state|=f;}
inline void lv_obj_remove_state(lv_obj_t*o,unsigned f){o->state&=~f;}
inline bool lv_obj_has_state(lv_obj_t*o,unsigned f){return (o->state&f)!=0;}
inline void lv_obj_move_foreground(lv_obj_t*){}
inline unsigned lv_color_hex(unsigned c){return c;}
inline void lv_label_set_long_mode(lv_obj_t*o,unsigned m){o->long_mode=m;}
inline void lv_label_set_text(lv_obj_t*o,const char*s){o->value=s;++label_writes;}
inline const char*lv_label_get_text(lv_obj_t*o){return o->value.c_str();}
inline void lv_obj_add_event_cb(lv_obj_t*o,void(*f)(lv_event_t*),unsigned,void*u){o->cb=f;o->user=u;}
inline void*lv_event_get_user_data(lv_event_t*e){return e->user;}
inline void lv_obj_delete(lv_obj_t*){}
#define STYLE(name) template<class... A>inline void name(A...){}
STYLE(lv_obj_set_style_bg_color) STYLE(lv_obj_set_style_bg_opa)
STYLE(lv_obj_set_style_border_width) STYLE(lv_obj_set_style_pad_all)
STYLE(lv_obj_set_style_radius) STYLE(lv_obj_set_style_text_font)
STYLE(lv_obj_set_style_text_color) STYLE(lv_obj_set_style_shadow_width)
STYLE(lv_obj_set_style_border_color) STYLE(lv_obj_set_style_text_align)
'''
DRIVER = r'''
#include <cassert>
#include <cstdio>
#include "file_transfer.h"
#include "serial_transport.h"
#include "file_transfer_ui.cpp"
extern "C" const lv_font_t lv_font_cjk_16 = {};
static ft_snapshot_t worker_snapshot;
static ft_request_t submitted;
static int start_calls=0,cancel_calls=0,confirm_calls=0,auto_calls=0,page_calls=0;
static int dirty_calls=0,refresh_calls=0,status_calls=0;
static int lock_depth=0;
static int64_t time_us=0;
static bool owned=false,stored_auto=false,page_ready=false;
static size_t requested_page=0, published_page=0;
static size_t published_count=5;
static bool published_next=true;
static bool reject_start=false;
static void boundary(){assert(lock_depth==0);}
bool lvgl_port_lock(uint32_t){assert(lock_depth==0);++lock_depth;return true;}
void lvgl_port_unlock(){assert(lock_depth==1);--lock_depth;}
int64_t esp_timer_get_time(){return time_us;}
void file_transfer_get_snapshot(ft_snapshot_t*s){boundary();*s=worker_snapshot;}
bool file_transfer_get_auto_receive(){boundary();return stored_auto;}
void file_transfer_set_auto_receive(bool b){boundary();stored_auto=b;++auto_calls;}
bool file_transfer_start(const ft_request_t&r){boundary();submitted=r;++start_calls;
 if(reject_start)return false;
 owned=true;worker_snapshot=ft_snapshot_t{};worker_snapshot.busy=true;
 worker_snapshot.phase=ft_phase_t::PREPARING;worker_snapshot.direction=r.direction;worker_snapshot.protocol=r.protocol;
 return true;}
void file_transfer_cancel(){boundary();++cancel_calls;}
bool file_transfer_is_busy(){boundary();return worker_snapshot.busy;}
bool file_transfer_owns_serial(){boundary();return owned;}
void file_transfer_confirm_peer_stopped(){boundary();++confirm_calls;
 worker_snapshot.recovery=false;worker_snapshot.phase=ft_phase_t::FAILED;owned=false;}
void file_transfer_request_page(size_t p){boundary();++page_calls;requested_page=p;}
bool file_transfer_take_page(ft_file_t*f,size_t*c,bool*n,size_t*p,char*e,size_t){boundary();
 if(!page_ready)return false;page_ready=false;*c=published_count;*n=published_next;*p=published_page;e[0]=0;
 for(size_t i=0;i<*c;i++){snprintf(f[i].name,sizeof(f[i].name),"FILE%zu.BIN",i);f[i].size=i*100;}
 return true;}
const char*ft_protocol_name(ft_protocol_t p){return p==ft_protocol_t::PLAIN?"Plain":p==ft_protocol_t::XMODEM?"XMODEM":p==ft_protocol_t::YMODEM?"YMODEM":"ZMODEM";}
const char*serial_transport_get_name(){return "USB";}
uint32_t serial_transport_get_baud_rate(){return 115200;}
const char*serial_transport_get_status(){return "Ready";}
void term_mark_all_dirty(){boundary();++dirty_calls;}
void term_refresh_display(){boundary();++refresh_calls;}
void update_status_bar(){boundary();++status_calls;}
static void tick(){time_us+=250000;file_transfer_ui_service();assert(lock_depth==0);}
static void click(button_t b){assert(b.obj->cb);lv_event_t e{b.obj->user};
 lock_depth=1;b.obj->cb(&e);lock_depth=0;}
static void key(const char*k,bool c=false,bool a=false){assert(file_transfer_ui_handle_key(k,c,a));}
static void finish(){worker_snapshot.busy=false;worker_snapshot.phase=ft_phase_t::COMPLETE;
 worker_snapshot.transferred=100;worker_snapshot.total=100;worker_snapshot.total_known=true;
 snprintf(worker_snapshot.message,sizeof(worker_snapshot.message),"Saved successfully");owned=false;tick();}
static void close(){file_transfer_ui_close();assert(file_transfer_ui_is_open());tick();assert(!file_transfer_ui_is_open());}
static void publish(size_t p=0){published_page=p;page_ready=true;tick();}
static void numeric(const char *n){key("a",true,false);key(n);key("enter");tick();}
int main(){
 assert(!file_transfer_ui_handle_key("q",false,false));
 file_transfer_ui_open();assert(file_transfer_ui_is_open());assert(page_calls==0);tick();assert(page_calls==1);publish();
 // Explicit parent sizes, all touch buttons >=56, all children in their parent,
 // no scrollable objects and no screen-level child picker/reparenting.
 for(auto*o:objects){assert(o->w>0&&o->h>0);assert(!(o->flags&LV_OBJ_FLAG_SCROLLABLE));
  if(o->cb&&o!=s_scrim)assert(o->h>=56);
  if(o->parent!=&screen){assert(o->x>=0&&o->y>=0);assert(o->x+o->w<=o->parent->w);assert(o->y+o->h<=o->parent->h);}}
 assert(s_overlay->h==700);assert(s_modal->parent==s_overlay&&s_scrim->parent==s_overlay);
 // Unchanged snapshot does not mutate text on repeated polls.
 int writes=label_writes;tick();assert(label_writes==writes);
 key("down");key("down");key("enter");tick();assert(s_selected==1);
 assert(!strcmp(s_request.filename,"FILE1.BIN"));
 click(s_next);assert(page_calls==1);tick();assert(page_calls==2&&requested_page==1);
 assert(s_loading&&s_selected==-1);publish(0);assert(s_loading);publish(1);assert(!s_loading&&s_page==1);
 key("left");tick();assert(requested_page==0);publish();
 // Fixed picker contains Plain only for Send; Receive transition syncs to Z.
 click(s_protocol);tick();assert(s_modal_mode==modal_t::PROTOCOL);
 click(s_options[0]);tick();assert(s_request.protocol==ft_protocol_t::PLAIN);
 click(s_direction);tick();assert(s_request.direction==ft_direction_t::RECEIVE);
 assert(s_request.protocol==ft_protocol_t::ZMODEM);
 click(s_protocol);tick();assert(protocol_count()==3);assert(lv_obj_has_flag(s_options[3].obj,LV_OBJ_FLAG_HIDDEN));
 click(s_options[0]);tick();assert(s_request.protocol==ft_protocol_t::XMODEM);
 click(s_crc);tick();assert(s_request.crc_only);
 click(s_exact);tick();numeric("0");assert(s_request.expected_size_known&&s_request.expected_size==0);
 click(s_exact);tick();key("a",true,false);key("enter");tick();assert(!s_request.expected_size_known);
 click(s_exact);tick();numeric("2147483648");assert(s_modal_mode==modal_t::EXACT);key("escape");tick();assert(s_modal_mode==modal_t::NONE);
 click(s_auto);assert(auto_calls==0);tick();assert(auto_calls==1&&stored_auto);
 // Start callback has no controller side effect; service owns the boundary.
 click(s_start);assert(start_calls==0);tick();assert(start_calls==1&&owned);
 assert(submitted.direction==ft_direction_t::RECEIVE&&submitted.protocol==ft_protocol_t::XMODEM);
 key("c",true,false);key("s",true,true);key("down");tick();assert(cancel_calls==0&&owned);
 key("escape");tick();assert(cancel_calls==1&&file_transfer_ui_is_open());
 worker_snapshot.busy=false;worker_snapshot.recovery=true;worker_snapshot.phase=ft_phase_t::RECOVERY;tick();
 key("escape");key("enter");tick();assert(confirm_calls==0&&file_transfer_ui_is_open());
 click(s_peer);assert(confirm_calls==0);tick();assert(confirm_calls==1&&!owned);
 assert(file_transfer_ui_is_open());key("tab");key("enter");tick();assert(!file_transfer_ui_is_open());
 // Arbitrary rate up to uint32 max, X block toggle and no Plain Receive.
 file_transfer_ui_open();tick();publish();click(s_protocol);tick();click(s_options[0]);tick();
 click(s_rate);tick();numeric("4294967295");assert(s_request.plain_bytes_per_second==UINT32_MAX);
 click(s_rate);tick();numeric("4294967296");assert(s_modal_mode==modal_t::RATE);key("escape");tick();
 click(s_protocol);tick();click(s_options[1]);tick();click(s_block);tick();assert(s_request.block_1k);
 // Cancel Start+Esc in the same poll, before serial ownership is acquired.
 key("down");tick();click(s_start);key("escape");tick();assert(start_calls==1&&!file_transfer_ui_is_open());
 file_transfer_ui_open();tick();publish();key("down");tick();click(s_start);tick();assert(start_calls==2);finish();
 assert(file_transfer_ui_is_open());assert(!strcmp(lv_label_get_text(s_notice_label),"Saved successfully"));
 key("up");tick();assert(file_transfer_ui_is_open());close();
 assert(dirty_calls==refresh_calls&&refresh_calls==status_calls&&dirty_calls==3);
 // Auto snapshot opens with the real mode; no extra page scan or Start.
 worker_snapshot.busy=true;worker_snapshot.direction=ft_direction_t::RECEIVE;
 worker_snapshot.protocol=ft_protocol_t::ZMODEM;owned=true;tick();
 assert(file_transfer_ui_is_open()&&s_started&&s_request.direction==ft_direction_t::RECEIVE);
 file_transfer_ui_close();tick();assert(file_transfer_ui_is_open());finish();close();
 puts("PASS: geometry, callback boundaries, paging, choices, numeric input, start/Esc, busy keys, recovery, result retention, auto attach, changed-only labels");
}
'''

with tempfile.TemporaryDirectory(prefix="tab5-ui-test-") as temporary:
    tmp = Path(temporary)
    headers = {
        "lvgl.h": LVGL,
        "esp_err.h": "#pragma once\nusing esp_err_t=int;\n",
        "m5_tab5_component.h": "#pragma once\nnamespace m5::tab5 { class m5tab5_component {}; }\n",
        "esp_timer.h": "#pragma once\n#include <cstdint>\nint64_t esp_timer_get_time();\n",
        "lvgl_port.h": "#pragma once\n#include <cstdint>\nbool lvgl_port_lock(uint32_t);\nvoid lvgl_port_unlock();\n",
        "freertos/FreeRTOS.h": "#pragma once\nusing portMUX_TYPE=int;\n#define portMUX_INITIALIZER_UNLOCKED 0\n#define portENTER_CRITICAL(p) ((void)(p))\n#define portEXIT_CRITICAL(p) ((void)(p))\n",
    }
    for name, content in headers.items():
        file = tmp / name
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(content)
    driver = tmp / "driver.cpp"
    driver.write_text(DRIVER)
    executable = tmp / "ui_test"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-Wno-misleading-indentation", "-Wno-format", "-I", str(tmp),
                    "-I", str(ROOT / "main"), str(driver), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
