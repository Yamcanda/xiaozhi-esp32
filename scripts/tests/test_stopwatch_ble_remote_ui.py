"""Host tests for the real BLE remote UI with fake LVGL and BLE services.

The object tree and timer are simulated; this does not validate actual display,
input hardware, BLE pairing/security or radio delivery.
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
BOARD = ROOT / "main/boards/m5stack/stopwatch"
COMPILER = shutil.which("c++") or shutil.which("g++")

LVGL = r'''
#pragma once
#include <cstdint>
#include <string>
#include <vector>
struct lv_font_t {};
struct lv_point_precise_t { int x, y; };
#define LV_FONT_DECLARE(name) extern lv_font_t name
using lv_state_t = int;
constexpr int LV_OBJ_FLAG_HIDDEN=1, LV_OBJ_FLAG_SCROLLABLE=2, LV_OBJ_FLAG_GESTURE_BUBBLE=4,
    LV_OBJ_FLAG_CLICKABLE=8, LV_TEXT_ALIGN_CENTER=0, LV_STATE_PRESSED=1,
    LV_STATE_CHECKED=2, LV_OPA_COVER=255, LV_EVENT_CLICKED=1, LV_INDEV_TYPE_POINTER=1,
    LV_ALIGN_TOP_LEFT=0, LV_ALIGN_CENTER=1, LV_TEXT_ALIGN_LEFT=1,
    LV_LABEL_LONG_SCROLL_CIRCULAR=2;
struct lv_event_t;
struct lv_obj_t {
    lv_obj_t* parent = nullptr;
    std::vector<lv_obj_t*> children;
    std::string text;
    int flags = LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE;
    int state = 0;
    int x = 0, y = 0, width = 0, height = 0, color = 0, text_color = 0, bg_opa = 0;
    int align = LV_ALIGN_TOP_LEFT, text_align = LV_TEXT_ALIGN_CENTER, long_mode = 0;
    const lv_point_precise_t* points = nullptr;
    int point_count = 0;
    const lv_font_t* font = nullptr;
    void (*callback)(lv_event_t*) = nullptr;
    void* user = nullptr;
};
struct lv_event_t { lv_obj_t* target; void* user; };
struct lv_timer_t { void (*callback)(lv_timer_t*); void* user; bool paused = false; };
struct lv_indev_t { int type; int waits = 0; lv_indev_t* next = nullptr; };
extern uint32_t now;
extern lv_timer_t* timer;
extern lv_indev_t pointer, keypad;
inline lv_obj_t* make(lv_obj_t* p) { auto* o = new lv_obj_t; o->parent=p; if(p) p->children.push_back(o); return o; }
inline lv_obj_t* lv_obj_create(lv_obj_t* p) { return make(p); }
inline lv_obj_t* lv_button_create(lv_obj_t* p) { return make(p); }
inline lv_obj_t* lv_label_create(lv_obj_t* p) { return make(p); }
inline lv_obj_t* lv_line_create(lv_obj_t* p) { return make(p); }
inline void lv_line_set_points(lv_obj_t* o,const lv_point_precise_t* points,int count) { o->points=points; o->point_count=count; }
inline void lv_obj_set_style_line_color(lv_obj_t*,int,int) {}
inline void lv_obj_set_style_line_width(lv_obj_t*,int,int) {}
inline void lv_obj_set_style_line_rounded(lv_obj_t*,bool,int) {}
inline void lv_obj_add_flag(lv_obj_t* o,int f) { o->flags |= f; }
inline void lv_obj_remove_flag(lv_obj_t* o,int f) { o->flags &= ~f; }
inline bool lv_obj_has_flag(lv_obj_t* o,int f) { return o->flags & f; }
inline lv_obj_t* lv_obj_get_parent(lv_obj_t* o) { return o->parent; }
inline void lv_obj_add_state(lv_obj_t* o,int s) { o->state |= s; }
inline void lv_obj_remove_state(lv_obj_t* o,int s) { o->state &= ~s; }
inline void lv_label_set_text(lv_obj_t* o,const char* s) { o->text=s; }
inline void lv_label_set_long_mode(lv_obj_t* o,int mode) { o->long_mode=mode; }
inline const char* lv_label_get_text(lv_obj_t* o) { return o->text.c_str(); }
inline void lv_obj_add_event_cb(lv_obj_t* o,void (*f)(lv_event_t*),int,void* user) { o->callback=f; o->user=user; }
inline void* lv_event_get_user_data(lv_event_t* e) { return e->user; }
inline void* lv_event_get_target(lv_event_t* e) { return e->target; }
inline lv_timer_t* lv_timer_create(void (*f)(lv_timer_t*),int,void* u) { timer=new lv_timer_t{f,u}; return timer; }
inline void lv_timer_pause(lv_timer_t* t) { t->paused=true; }
inline void lv_timer_resume(lv_timer_t* t) { t->paused=false; }
inline void* lv_timer_get_user_data(lv_timer_t* t) { return t->user; }
inline uint32_t lv_tick_get() { return now; }
inline uint32_t lv_tick_elaps(uint32_t start) { return now-start; }
inline lv_indev_t* lv_indev_get_next(lv_indev_t* i) { return i ? i->next : &pointer; }
inline int lv_indev_get_type(lv_indev_t* i) { return i->type; }
inline void lv_indev_wait_release(lv_indev_t* i) { ++i->waits; }
inline void lv_obj_remove_style_all(lv_obj_t*) {}
inline void lv_obj_set_pos(lv_obj_t* o,int x,int y) { o->x=x; o->y=y; }
inline void lv_obj_set_width(lv_obj_t* o,int w) { o->width=w; }
inline void lv_obj_set_size(lv_obj_t* o,int w,int h) { o->width=w; o->height=h; }
inline void lv_obj_set_style_text_align(lv_obj_t* o,int align,int) { o->text_align=align; }
inline void lv_obj_set_style_text_color(lv_obj_t* o,int c,int state) { if (!state) o->text_color=c; }
inline void lv_obj_set_style_text_font(lv_obj_t* o,const lv_font_t* font,int) { o->font=font; }
inline void lv_obj_set_style_radius(lv_obj_t*,int,int) {}
inline void lv_obj_set_style_bg_color(lv_obj_t* o,int c,int state) { if (!state) o->color=c; }
inline void lv_obj_set_style_bg_opa(lv_obj_t* o,int opacity,int) { o->bg_opa=opacity; }
inline void lv_obj_align(lv_obj_t* o,int align,int x,int y) { o->align=align; lv_obj_set_pos(o,x,y); }
inline void lv_obj_center(lv_obj_t* o) { lv_obj_align(o,LV_ALIGN_CENTER,0,0); }
inline int lv_color_white() { return 0xffffff; }
inline int lv_color_black() { return 0; }
inline int lv_color_hex(int c) { return c; }
'''

DRIVER = r'''
#include <cassert>
#include <cmath>
#include <string>
#include <utility>
#include <vector>
#include "lvgl.h"
#include "stopwatch_ble_remote.h"
uint32_t now=0;
lv_timer_t* timer=nullptr;
lv_indev_t keypad{0}, pointer{LV_INDEV_TYPE_POINTER,0,&keypad};
lv_font_t font_noto_sans_basic_20_4, font_noto_sans_basic_30_4;
#if CONFIG_LANGUAGE_ZH_CN
extern "C" {
lv_font_t font_stopwatch_weather_20, font_stopwatch_weather_30;
}
#endif
namespace StopwatchBleRemote {
State state=State::Stopped;
ClearBondsResult clear_result=ClearBondsResult::Idle;
bool pairing=false, accept=true, error_link=false, active=false, terminal=false, repeat_rejected=false, clear_supported=true;
bool touch_ready=true;
bool IsSwipeReady() { return active && state==State::Connected && touch_ready; }
bool HasConnection() { return state==State::Connecting || state==State::Connected || error_link; }
std::vector<std::string> calls;
unsigned cancellations=0;
void CancelPendingKeys() { ++cancellations; }
bool Activate() { calls.push_back("activate"); return active=accept; }
Recovery GetRecovery() { return terminal ? Recovery::RestartRequired : Recovery::Retry; }
void Deactivate() { calls.push_back("deactivate"); active=false; pairing=false; }
bool BeginPairing() { calls.push_back("pair"); return accept && active; }
bool IsPairing() { return pairing; }
bool RepeatPairingRejected() { return repeat_rejected; }
void Stop() { calls.push_back("stop"); terminal=true; active=false; }
State GetState() { return state; }
bool ClearBondsSupported() { return clear_supported; }
bool ClearBonds() { calls.push_back("clear"); if (accept) clear_result=ClearBondsResult::Pending; return accept; }
ClearBondsResult GetClearBondsResult() { return clear_result; }
bool Disconnect() { calls.push_back("disconnect"); return accept && active; }
#define CMD(name, text) bool name() { calls.push_back(text); return accept; }
CMD(SendPptPrevious,"ppt-prev") CMD(SendPptNext,"ppt-next")
CMD(SendMediaPrevious,"media-prev") CMD(SendMediaNext,"media-next")
CMD(SendMediaPlayPause,"play") CMD(SendVolumeDown,"down") CMD(SendVolumeUp,"up")
CMD(SendSwipeUp,"swipe-up") CMD(SendSwipePause,"swipe-pause") CMD(SendSwipeDown,"swipe-down")
}
#include "stopwatch_ble_remote_ui.cc"
#if CONFIG_LANGUAGE_ZH_CN
#define EXPECT_TEXT(english, chinese) chinese
#else
#define EXPECT_TEXT(english, chinese) english
#endif
using namespace StopwatchBleRemote;
bool visible(lv_obj_t* o) { for (;o;o=o->parent) if (o->flags & LV_OBJ_FLAG_HIDDEN) return false; return true; }
lv_obj_t* label(lv_obj_t* o,const std::string& text, bool only_visible=true) {
    if (o->text==text && (!only_visible || visible(o))) return o;
    for (auto* c : o->children) if (auto* found=label(c,text,only_visible)) return found;
    return nullptr;
}
lv_obj_t* button(lv_obj_t* root,const std::string& text, bool only_visible=true) {
    auto* l=label(root,text,only_visible); assert(l && l->parent && l->parent->callback); return l->parent;
}
void click(lv_obj_t* b) { assert(b && b->callback); lv_event_t e{b,b->user}; b->callback(&e); }
void tick() { assert(timer && !timer->paused); timer->callback(timer); }
lv_obj_t* child_at(lv_obj_t* parent,int x,int y,int width,int height) {
    for (auto* child : parent->children)
        if (child->x==x && child->y==y && child->width==width && child->height==height) return child;
    assert(false); return nullptr;
}
lv_obj_t* button_at(lv_obj_t* root,int x,int y,int width,int height) {
    if (visible(root) && root->callback && root->x==x && root->y==y &&
        root->width==width && root->height==height) return root;
    for (auto* child : root->children)
        if (auto* found=button_at(child,x,y,width,height)) return found;
    return nullptr;
}
// Simplified LVGL hit test: topmost visible clickable object at a point, with
// parent clipping. Test points are away from rounded corners.
lv_obj_t* hit(lv_obj_t* o,int x,int y,int parent_x=0,int parent_y=0) {
    if (!visible(o)) return nullptr;
    const int ox=parent_x+o->x, oy=parent_y+o->y;
    if (x<ox || y<oy || x>=ox+o->width || y>=oy+o->height) return nullptr;
    for (auto it=o->children.rbegin();it!=o->children.rend();++it)
        if (auto* target=hit(*it,x,y,ox,oy)) return target;
    return o->flags & LV_OBJ_FLAG_CLICKABLE ? o : nullptr;
}
void check_mode(lv_obj_t* root,int mode) {
    auto* ppt=label(root,"PPT"); auto* media_label=label(root,EXPECT_TEXT("Media", "媒体"));
    auto* swipe=label(root,EXPECT_TEXT("Swipe", "滑动"));
    assert(ppt && media_label && swipe && ppt->parent==media_label->parent && ppt->parent==swipe->parent);
    auto* toggle=ppt->parent;
    assert(toggle->callback && toggle->x==98 && toggle->y==101 && toggle->width==270 && toggle->height==54);
    auto* menu=button(root,"...");
    assert(menu->y+menu->height+6<=toggle->y);
    // Actual font line heights: basic English 28, weather Chinese 31 pixels.
#if CONFIG_LANGUAGE_ZH_CN
    constexpr int line_height=31;
#else
    constexpr int line_height=28;
#endif
    for (auto* text : {ppt,media_label,swipe}) {
        assert(text->align==LV_ALIGN_TOP_LEFT);
        assert(std::abs(2*text->y+line_height-toggle->height)<=1);
    }
    assert(ppt->x==4 && ppt->width==87 && media_label->x==91 && media_label->width==87 &&
           swipe->x==178 && swipe->width==88);
    for (auto* text : {ppt,media_label,swipe}) {
        assert(!(text->flags & LV_OBJ_FLAG_CLICKABLE));
        assert(text->x>=4 && text->x+text->width<=toggle->width-4);
    }
    auto* indicator=child_at(toggle,mode==0 ? 4 : mode==1 ? 91 : 178,4,87,46);
    assert(indicator->color==0xC8F4A1 && !(indicator->flags & LV_OBJ_FLAG_CLICKABLE));
    assert(hit(root,toggle->x+toggle->width/2,toggle->y+toggle->height-2)==toggle);
    assert(ppt->text_color==(mode==0 ? 0x172819 : 0xA8B9A7));
    assert(media_label->text_color==(mode==1 ? 0x172819 : 0xA8B9A7));
    assert(swipe->text_color==(mode==2 ? 0x172819 : 0xA8B9A7));
}
void check_icon_center(lv_obj_t* button, int expected_lines, int target_y) {
    int min_x=1000, max_x=-1000, min_y=1000, max_y=-1000, lines=0;
    for (auto* child : button->children) {
        if (!child->points) continue;
        ++lines;
        assert(!(child->flags & LV_OBJ_FLAG_CLICKABLE));
        assert(child->align==LV_ALIGN_TOP_LEFT);
        for (int i=0;i<child->point_count;++i) {
            const int x=child->x+child->points[i].x, y=child->y+child->points[i].y;
            if (x<min_x) min_x=x;
            if (x>max_x) max_x=x;
            if (y<min_y) min_y=y;
            if (y>max_y) max_y=y;
        }
    }
    assert(lines==expected_lines);
    // Compare line geometry, not the line object's usually asymmetric bounds.
    assert(std::abs(min_x+max_x-button->width)<=1);
    assert(std::abs(min_y+max_y-2*target_y)<=1);
}
void check_icon_only(lv_obj_t* button) {
    assert(button && button->callback && !button->children.empty());
    for (auto* child : button->children) assert(child->points);
}
void check_disjoint(lv_obj_t* a, lv_obj_t* b) {
    assert(a->parent==b->parent);
    assert(a->x+a->width<=b->x || b->x+b->width<=a->x ||
           a->y+a->height<=b->y || b->y+b->height<=a->y);
}
void check_gap(lv_obj_t* a,lv_obj_t* b,int minimum) {
    assert(a->parent==b->parent);
    assert(a->x+a->width+minimum<=b->x || b->x+b->width+minimum<=a->x ||
           a->y+a->height+minimum<=b->y || b->y+b->height+minimum<=a->y);
}
void check_toggle_gap(lv_obj_t* root,lv_obj_t* control) {
    auto* toggle=label(root,"PPT")->parent;
    assert(toggle->parent==control->parent->parent);
    assert(control->y-(toggle->y+toggle->height)>=22);
}
void check_circle(lv_obj_t* o) {
    if (visible(o) && o->callback) {
        int x=0, y=0;
        for (auto* p=o; p && p->parent; p=p->parent) { x+=p->x; y+=p->y; }
        for (int px : {x, x+o->width}) for (int py : {y, y+o->height}) {
            const int dx=px-233, dy=py-233;
            assert(dx*dx+dy*dy<=233*233);
        }
    }
    for (auto* child : o->children) check_circle(child);
}
int main(int argc,char** argv) {
    assert(argc==2); const std::string test=argv[1];
    auto* screen=lv_obj_create(nullptr);
    StopwatchBleRemoteUi ui;
    int haptics=0, haptic_cancels=0;
    ui.SetHapticCallback([&](){++haptics;});
    ui.SetHapticCancelCallback([&](){++haptic_cancels;});
    ui.Setup(screen); ui.Setup(screen);
    assert(screen->children.size()==1 && timer->paused);
    if (test=="start-failure") accept=false;
    ui.Open(); assert((calls==std::vector<std::string>{"activate"}));
    assert(!visible(ui.root()) && !timer->paused);
    lv_obj_remove_flag(ui.root(),LV_OBJ_FLAG_HIDDEN); // Shell's RenderPage.
    if (test=="pairing") {
        state=State::Advertising; tick();
        assert(label(ui.root(),"Waiting for known host") && label(ui.root(),"Connect a device"));
        check_circle(ui.root());
        auto* pair=button(ui.root(),"Pair"); click(pair);
        assert(calls.back()=="pair" && label(ui.root(),"Pairing requested"));
        pairing=true; tick(); assert(label(ui.root(),"Pairing open (60 sec)"));
        pairing=false; tick(); assert(label(ui.root(),"Waiting for known host"));
        accept=false; click(pair); assert(label(ui.root(),"Busy. Try again."));
        accept=true; state=State::Connecting; tick();
        assert(label(ui.root(),"Connected - not ready") && label(ui.root(),"Disconnect"));
        const auto before=calls.size(); ui.HandleButton(0);
        assert(calls.size()==before && label(ui.root(),"Connect a host first"));
        click(button(ui.root(),"Disconnect")); assert(calls.back()=="disconnect");
        state=State::Connected; tick();
        assert(label(ui.root(),"Connected") && label(ui.root(),"PPT"));
        click(button(ui.root(),"...")); click(button(ui.root(),"Disconnect"));
        assert(calls.back()=="disconnect");
        state=State::Connecting; tick();
        click(button(ui.root(),"Disconnect")); assert(calls.back()=="disconnect");
        state=State::Error; terminal=true; error_link=true; tick();
        assert(label(ui.root(),"Error - restart device") && label(ui.root(),"Disconnect"));
        const auto error_count=calls.size(); ui.HandleButton(0);
        assert(calls.size()==error_count);
        click(button(ui.root(),"Disconnect")); assert(calls.back()=="disconnect");
        error_link=false; tick(); assert(label(ui.root(),"Restart"));
        const auto before_retry=calls.size();
        click(button(ui.root(),"Restart"));
        assert(calls.size()==before_retry && label(ui.root(),"Restart device first"));
        click(button(ui.root(),"Back")); assert(label(ui.root(),"Connection error"));
    } else if (test=="repeat-diagnostic") {
        state=State::Advertising; tick();
        repeat_rejected=true; tick();
        assert(label(ui.root(),"Repeat pairing rejected"));
        assert(label(ui.root(),"Open settings to clear bonds"));
        const auto before=calls.size();
        click(button(ui.root(),"Pair"));
        assert(calls.size()==before+1 && calls.back()=="pair");
        assert(label(ui.root(),"Repeat pairing rejected"));
        terminal=true; tick();
        assert(label(ui.root(),"Error - restart device"));
        terminal=false; repeat_rejected=false; tick();
        assert(label(ui.root(),"Waiting for known host"));
    } else if (test=="repeat-unsupported") {
        clear_supported=false;
        state=State::Advertising; repeat_rejected=true; tick();
        assert(label(ui.root(),EXPECT_TEXT("Repeat pairing rejected", "重复配对被拒绝")));
        assert(label(ui.root(),EXPECT_TEXT("Clear unavailable on this SDK", "当前系统无法清除配对")));
        assert(!label(ui.root(),EXPECT_TEXT("Open settings to clear bonds", "请在设置中清除配对记录")));
        const auto before=calls.size();
        click(button(ui.root(),"..."));
        assert(label(ui.root(),EXPECT_TEXT("Clear unavailable on this SDK", "当前系统无法清除配对")));
        assert(!label(ui.root(),EXPECT_TEXT("Clear all bonds", "清除所有配对")));
        assert(calls.size()==before);
    } else if (test=="clear-unavailable") {
        state=State::Connected; tick();
        click(button(ui.root(),"..."));
        assert(label(ui.root(),"Device settings"));
        const auto count=calls.size();
        click(button(ui.root(),"Clear all bonds"));
        assert(label(ui.root(),"Clear all BLE bonds?"));
        auto* confirm_view=label(ui.root(),"Clear all BLE bonds?")->parent;
        assert(confirm_view->bg_opa==0 && !(confirm_view->flags & LV_OBJ_FLAG_CLICKABLE));
        auto* menu_guard=child_at(confirm_view,315,51,52,44);
        assert(menu_guard->bg_opa==0 && (menu_guard->flags & LV_OBJ_FLAG_CLICKABLE));
        auto* menu=button(ui.root(),"...");
        assert(menu->x==menu_guard->x && menu->y==menu_guard->y &&
               menu->width==menu_guard->width && menu->height==menu_guard->height);
        assert(label(ui.root(),"Connected"));
        click(menu);  // Even a stale direct callback cannot dismiss the confirmation.
        assert(label(ui.root(),"Clear all BLE bonds?") && calls.size()==count);
        assert(label(ui.root(),"All BLE pairing and privacy data\nwill be logically removed on restart.\nAll hosts must pair again."));
        assert(calls.size()==count);
        click(button(ui.root(),"Cancel"));
        assert(calls.size()==count);
        click(button(ui.root(),"Clear all bonds"));
        click(button(ui.root(),"Confirm"));
        assert(calls.size()==count+1 && calls.back()=="clear");
        assert(label(ui.root(),"Preparing..."));
        clear_result=ClearBondsResult::RestartRequired; tick();
        assert(label(ui.root(),"Restart device to clear"));
        clear_result=ClearBondsResult::Failed; tick();
        assert(label(ui.root(),"Clear failed; restart needed"));
        clear_result=ClearBondsResult::Succeeded; tick();
        assert(label(ui.root(),"Store cleared on restart"));
        check_circle(ui.root());
    } else if (test=="error-reopen") {
        state=State::Error; terminal=true; tick();
        assert(label(ui.root(),"Error - restart device"));
        ui.Close();
        const auto closed=calls.size();
        ui.Open();
        assert(calls.size()==closed && state==State::Error && !timer->paused);
        lv_obj_remove_flag(ui.root(),LV_OBJ_FLAG_HIDDEN);
        assert(label(ui.root(),"Error - restart device") && label(ui.root(),"Connection error"));
        assert(!label(ui.root(),"Start failed. Tap Retry."));
        click(button(ui.root(),"Restart"));
        assert(calls.size()==closed && label(ui.root(),"Restart device first"));
        ui.Close();
        error_link=true;
        const auto with_link=calls.size();
        ui.Open();
        assert(calls.size()==with_link && state==State::Error);
        lv_obj_remove_flag(ui.root(),LV_OBJ_FLAG_HIDDEN);
        assert(label(ui.root(),"Error - restart device") && label(ui.root(),"Restart"));
        assert(!label(ui.root(),"Disconnect"));
        click(button(ui.root(),"Restart"));
        assert(calls.size()==with_link && label(ui.root(),"Restart device first"));
    } else if (test=="retryable-error") {
        state=State::Error; tick();
        assert(label(ui.root(),"Error - tap Retry") && label(ui.root(),"Retry"));
        auto* retry=button(ui.root(),"Retry");
        const auto before=calls.size();
        click(retry);
        assert(calls.size()==before+1 && calls.back()=="activate");
        assert(label(ui.root(),"Start requested. Then tap Pair.") && state==State::Error);
        state=State::Advertising; tick();
        assert(label(ui.root(),"Pair"));
        state=State::Error; tick();
        ui.Close();
        const auto closed=calls.size();
        ui.Open();
        assert(calls.size()==closed+1 && calls.back()=="activate" && state==State::Error);
        lv_obj_remove_flag(ui.root(),LV_OBJ_FLAG_HIDDEN);
        assert(label(ui.root(),"Error - tap Retry") && label(ui.root(),"Retry"));
        state=State::Advertising; tick();
        assert(label(ui.root(),"Pair"));
    } else if (test=="retry-reset-race") {
        state=State::Error; tick();
        auto* retry=button(ui.root(),"Retry");
        const auto before=calls.size();
        terminal=true;  // Reset after rendering Retry, before the click.
        click(retry);
        assert(calls.size()==before && label(ui.root(),"Restart"));
        assert(label(ui.root(),"Error - restart device"));
        click(button(ui.root(),"Restart"));
        assert(calls.size()==before && label(ui.root(),"Restart device first"));
    } else if (test=="status-geometry") {
        // The fake stores geometry and overflow mode, not actual font rasterization.
        auto check_status=[&](const char* text) {
            auto* status=label(ui.root(),text); assert(status);
            auto* dot=child_at(ui.root(),89,69,9,9);
            auto* menu=button(ui.root(),"...");
            assert(status->parent==dot->parent && status->parent==menu->parent);
            assert(status->text_align==LV_TEXT_ALIGN_LEFT);
            assert(status->long_mode==LV_LABEL_LONG_SCROLL_CIRCULAR);
            assert(status->x-dot->x-dot->width<=8 && status->x>=dot->x+dot->width);
            assert(status->x+status->width<=menu->x);
            assert(std::abs(2*dot->y+dot->height-(2*menu->y+menu->height))<=1);
#if CONFIG_LANGUAGE_ZH_CN
            constexpr int line_height=31;
#else
            constexpr int line_height=28;
#endif
            assert(std::abs(2*status->y+line_height-(2*menu->y+menu->height))<=2);
            // Status box fits within the round screen at both vertical extremes.
            for (int x : {status->x,status->x+status->width})
                for (int y : {status->y,status->y+line_height})
                    assert((x-233)*(x-233)+(y-233)*(y-233)<=233*233);
            check_circle(ui.root());
        };
        check_status(EXPECT_TEXT("Stopped", "已停止"));
        state=State::Advertising; tick();
        check_status(EXPECT_TEXT("Waiting for known host", "等待已配对主机"));
        pairing=true; tick(); check_status(EXPECT_TEXT("Pairing open (60 sec)", "配对开放中(60秒)"));
        pairing=false; repeat_rejected=true; tick();
        check_status(EXPECT_TEXT("Repeat pairing rejected", "重复配对被拒绝"));
        repeat_rejected=false; state=State::Connecting; tick();
        check_status(EXPECT_TEXT("Connected - not ready", "已连接，未就绪"));
        state=State::Connected; tick(); check_status(EXPECT_TEXT("Connected", "已连接"));
        click(button(ui.root(),"..."));
        check_status(EXPECT_TEXT("Connected", "已连接"));
        click(button(ui.root(),EXPECT_TEXT("Back", "返回")));
        state=State::Error; tick(); check_status(EXPECT_TEXT("Error - tap Retry", "出错，请点重试"));
        terminal=true; tick(); check_status(EXPECT_TEXT("Error - restart device", "出错，请重启设备"));
    } else if (test=="mode-cancellation") {
        assert(cancellations==0);
        state=State::Connected; tick(); tick();
        assert(cancellations==0); // Redraw, connection updates and opening PPT do not cancel.
        auto* toggle=label(ui.root(),"PPT")->parent;
        click(toggle); assert(cancellations==1); check_mode(ui.root(),1);
        tick(); tick(); assert(cancellations==1);
        ui.HandleButton(2); assert(cancellations==2); check_mode(ui.root(),2);
        ui.HandleButton(2); assert(cancellations==3); check_mode(ui.root(),0);
        click(toggle); assert(cancellations==4); check_mode(ui.root(),1);
        click(button(ui.root(),"..."));
        ui.HandleButton(2); click(toggle); assert(cancellations==4);
        click(button(ui.root(),EXPECT_TEXT("Back", "返回")));
        state=State::Advertising; tick();
        ui.HandleButton(2); assert(cancellations==4);
        ui.Close(); ui.Open();
        assert(cancellations==5); // Reopen resets Media to PPT.
        lv_obj_remove_flag(ui.root(),LV_OBJ_FLAG_HIDDEN);
        tick(); assert(cancellations==5);
    } else if (test=="swipe-readiness") {
        // Overall Connected can reflect only keyboard or consumer subscription.
        state=State::Connected; touch_ready=false; tick();
        assert(label(ui.root(),EXPECT_TEXT("Connected", "已连接")));
        auto* toggle=label(ui.root(),"PPT")->parent;
        click(toggle);  // Media must not be labeled with touch readiness.
        assert(label(ui.root(),EXPECT_TEXT("Connected", "已连接")));
        click(toggle);  // The status must change immediately on entering Swipe.
        assert(label(ui.root(),EXPECT_TEXT("Connected - not ready", "已连接，未就绪")));
        auto* dot=child_at(ui.root(),89,69,9,9);
        assert(dot->color==0xE5B66C);
        const auto before=calls.size();
        accept=false; ui.HandleButton(0);
        assert(calls.size()==before+1 && calls.back()=="swipe-up");
        assert(label(ui.root(),EXPECT_TEXT("Not sent. Try again.", "发送失败，请重试")));
        // Subscription changes do not necessarily change overall state.
        touch_ready=true; tick();
        assert(label(ui.root(),EXPECT_TEXT("Connected", "已连接")) && dot->color==0xC8F4A1);
        touch_ready=false; tick();
        assert(label(ui.root(),EXPECT_TEXT("Connected - not ready", "已连接，未就绪")) && dot->color==0xE5B66C);
        click(toggle); // Leaving Swipe restores generic connection status immediately.
        assert(label(ui.root(),EXPECT_TEXT("Connected", "已连接")) && dot->color==0xC8F4A1);
        click(toggle); click(toggle); // Return via Media to Swipe.
        assert(label(ui.root(),EXPECT_TEXT("Connected - not ready", "已连接，未就绪")));
        state=State::Connecting; tick();
        assert(label(ui.root(),EXPECT_TEXT("Connected - not ready", "已连接，未就绪")));
        state=State::Connected; touch_ready=true; tick();
        assert(label(ui.root(),EXPECT_TEXT("Connected", "已连接")));
    } else if (test=="settings-without-diagnostic") {
        state=State::Connected; tick();
        click(button(ui.root(),"..."));
        assert(label(ui.root(),EXPECT_TEXT("Device settings", "设备设置")));
        auto* disconnect=button(ui.root(),EXPECT_TEXT("Disconnect", "断开"));
        auto* clear=button(ui.root(),EXPECT_TEXT("Clear all bonds", "清除所有配对"));
        auto* back=button(ui.root(),EXPECT_TEXT("Back", "返回"));
        auto* haptic=button(ui.root(),EXPECT_TEXT("Haptics: Off", "触觉反馈: 关"));
        assert(disconnect->y==144 && clear->y==196 && haptic->y==248 && back->y==300);
        for (auto* b : {disconnect, clear, haptic, back}) {
            assert(b->width>=44 && b->height>=44);
        }
        check_gap(disconnect,clear,8); check_gap(clear,haptic,8); check_gap(haptic,back,8);
        assert(!label(ui.root(),EXPECT_TEXT("Curve test", "曲线测试"),false));
        assert(!label(ui.root(),EXPECT_TEXT("Send test", "发送测试"),false));
        const auto before=calls.size();
        auto* empty=hit(ui.root(),233,244);
        assert(!empty || !empty->callback);
        if (empty && empty->callback) click(empty);
        assert(calls.size()==before);
        check_circle(ui.root());
        click(disconnect); assert(calls.size()==before+1 && calls.back()=="disconnect");
        click(clear); assert(label(ui.root(),EXPECT_TEXT("Clear all BLE bonds?", "清除所有蓝牙配对?")));
        click(button(ui.root(),EXPECT_TEXT("Cancel", "取消")));
        assert(label(ui.root(),EXPECT_TEXT("Device settings", "设备设置")));
        click(back); assert(label(ui.root(),"PPT"));
    } else if (test=="haptics") {
        state=State::Connected; tick();
        auto* next=button_at(ui.root(),250,177,158,158);
        click(next); ui.HandleButton(1); assert(haptics==0);
        click(button(ui.root(),"..."));
        auto* toggle=button(ui.root(),EXPECT_TEXT("Haptics: Off", "触觉反馈: 关"));
        assert(hit(ui.root(),233,toggle->y+toggle->height/2)==toggle);
        click(toggle);
        assert(haptics==0 && haptic_cancels==0 && label(ui.root(),EXPECT_TEXT("Haptics: On", "触觉反馈: 开")));
        click(button(ui.root(),EXPECT_TEXT("Back", "返回")));
        click(next); ui.HandleButton(1); assert(haptics==2);
        accept=false; click(next); ui.HandleButton(1); assert(haptics==2);
        accept=true;
        ui.Close(); ui.Open(); lv_obj_remove_flag(ui.root(),LV_OBJ_FLAG_HIDDEN);
        click(next); assert(haptics==3 && haptic_cancels==0);
        click(button(ui.root(),"..."));
        assert(label(ui.root(),EXPECT_TEXT("Haptics: On", "触觉反馈: 开")));
        click(toggle); assert(haptics==3 && haptic_cancels==1 && label(ui.root(),EXPECT_TEXT("Haptics: Off", "触觉反馈: 关")));
        click(button(ui.root(),EXPECT_TEXT("Back", "返回")));
        click(next); ui.HandleButton(1); assert(haptics==3);
        click(toggle); // Hidden/stale settings callback cannot change the preference.
        click(button(ui.root(),"..."));
        assert(label(ui.root(),EXPECT_TEXT("Haptics: Off", "触觉反馈: 关")));
        click(button(ui.root(),EXPECT_TEXT("Back", "返回")));
        ui.Close(); ui.Open(); lv_obj_remove_flag(ui.root(),LV_OBJ_FLAG_HIDDEN);
        click(next); assert(haptics==3 && haptic_cancels==1);
        click(button(ui.root(),"..."));
        click(toggle); assert(haptic_cancels==1);  // Enabling does not cancel.
        click(toggle); assert(haptic_cancels==2);  // Each enabled-to-disabled transition cancels once.
        ui.SetHapticCancelCallback({});
        click(toggle); click(toggle);  // Missing callback remains safe.
        assert(haptic_cancels==2);
    } else if (test=="geometry") {
        state=State::Connected; tick();
        check_mode(ui.root(),false);
        auto* toggle=label(ui.root(),"PPT")->parent;
        // All three labels and the enlarged ends belong to the same cycling
        // target; the vertical gap must not trigger an action.
        for (int x : {110, 145, 233, 321, 356}) {
            assert(hit(ui.root(),x,128)==toggle);
            auto* gap_target=hit(ui.root(),x,166);
            assert(!gap_target || !gap_target->callback);
        }
        auto* prev=button_at(ui.root(),58,177,158,158);
        auto* next=button_at(ui.root(),250,177,158,158);
        check_icon_only(prev); check_icon_only(next);
        check_icon_center(prev,1,79); check_icon_center(next,1,79);
        check_gap(prev,next,10); check_toggle_gap(ui.root(),prev); check_toggle_gap(ui.root(),next);
        check_circle(ui.root());
        click(prev); click(next);
        assert((calls==std::vector<std::string>{"activate","ppt-prev","ppt-next"}));
        click(hit(ui.root(),110,128));
        check_mode(ui.root(),true);
        auto* controls=button(ui.root(),"-")->parent;
        auto* mprev=child_at(controls,43,189,104,104);
        auto* mnext=child_at(controls,319,189,104,104);
        auto* play=child_at(controls,177,185,112,112);
        auto* down=button(ui.root(),"-"); auto* up=button(ui.root(),"+");
        auto* volume=label(ui.root(),EXPECT_TEXT("Volume", "音量"));
        auto* volume_panel=child_at(controls,101,309,264,64);
        auto* hint=label(ui.root(),EXPECT_TEXT("A/B: prev/next   Double B: mode", "A/B: 上一/下一  双击B: 切换"));
        assert(hint && hint->y>=volume_panel->y+volume_panel->height+4);
        assert(down->y==volume_panel->y && up->y==volume_panel->y);
        assert(mprev->width>88 && mprev->height>88 && mnext->width>88 && mnext->height>88);
        assert(play->width==112 && play->height==112);
        check_gap(mprev,play,22); check_gap(play,mnext,22); check_gap(mprev,mnext,22);
        check_icon_center(mprev,2,52); check_icon_center(mnext,2,52);
        check_icon_center(play,3,56);
        for (auto* control : {mprev,play,mnext}) {
            check_icon_only(control); check_toggle_gap(ui.root(),control);
        }
        assert(down->width>=80 && down->height>=64 && up->width>=80 && up->height>=64);
        assert(down->color==0x2A3A2C && up->color==0x2A3A2C);
        assert(label(down,"-")->align==LV_ALIGN_CENTER && label(up,"+")->align==LV_ALIGN_CENTER);
#if CONFIG_LANGUAGE_ZH_CN
        assert(label(down,"-")->font==&font_stopwatch_weather_30 && label(up,"+")->font==&font_stopwatch_weather_30);
#else
        assert(label(down,"-")->font==&font_noto_sans_basic_30_4 && label(up,"+")->font==&font_noto_sans_basic_30_4);
#endif
        check_disjoint(down,up); check_disjoint(down,volume); check_disjoint(up,volume);
        for (auto* control : {mprev,play,mnext}) {
            check_gap(down,control,4); check_gap(up,control,4);
        }
        assert(play->y+play->height+4<=volume_panel->y);
        check_circle(ui.root());
        click(mprev); click(play); click(mnext); click(down); click(up);
        assert((calls==std::vector<std::string>{"activate","ppt-prev","ppt-next","media-prev","play","media-next","down","up"}));
        accept=false; click(play);
        auto* notice=label(ui.root(),EXPECT_TEXT("Not sent. Try again.", "发送失败，请重试"));
        assert(notice && notice->y>=volume_panel->y+volume_panel->height+4 && !visible(hint));
        accept=true;
        assert(hit(ui.root(),356,128)==toggle);
        click(hit(ui.root(),356,128));
        check_mode(ui.root(),2);
        auto* swipe_up=button_at(ui.root(),43,189,104,104);
        auto* swipe_down=button_at(ui.root(),319,189,104,104);
        auto* swipe_pause=button_at(ui.root(),177,185,112,112);
        check_icon_only(swipe_up); check_icon_only(swipe_pause); check_icon_only(swipe_down);
        check_toggle_gap(ui.root(),swipe_up); check_toggle_gap(ui.root(),swipe_pause);
        check_toggle_gap(ui.root(),swipe_down);
        check_icon_center(swipe_up,1,52); check_icon_center(swipe_down,1,52);
        check_icon_center(swipe_pause,2,56);
        check_gap(swipe_up,swipe_pause,22); check_gap(swipe_pause,swipe_down,22);
        check_gap(swipe_up,swipe_down,22);
        check_circle(ui.root());
        click(swipe_up); click(swipe_pause); click(swipe_down);
        assert((std::vector<std::string>(calls.end()-3,calls.end())==std::vector<std::string>{"swipe-up","swipe-pause","swipe-down"}));
        accept=false; click(swipe_pause);
        assert(label(ui.root(),EXPECT_TEXT("Not sent. Try again.", "发送失败，请重试")));
    } else if (test=="input") {
        ui.HandleButton(0); assert(calls.size()==1 && label(ui.root(),"Connect a host first") && haptics==0);
        state=State::Connected; tick();
        auto* prev=button_at(ui.root(),58,177,158,158); auto* next=button_at(ui.root(),250,177,158,158);
        assert(prev->width==158 && prev->height==158 && next->color==0xC8F4A1);
        check_circle(ui.root());
        auto* toggle=label(ui.root(),"PPT")->parent; assert(toggle->callback);
        check_mode(ui.root(),false);
        ui.HandleButton(0); ui.HandleButton(1); click(prev); click(next);
        assert((calls==std::vector<std::string>{"activate","ppt-prev","ppt-next","ppt-prev","ppt-next"}));
        assert(haptics==0);
        click(button(ui.root(),"..."));
        click(button(ui.root(),"Haptics: Off"));
        click(button(ui.root(),"Back"));
        const int before_toggle=pointer.waits;
        click(toggle); assert(pointer.waits==before_toggle+1 && keypad.waits==0);
        assert(!visible(prev) && label(ui.root(),"Volume")); check_mode(ui.root(),true);
        check_circle(ui.root());
        auto* controls=button(ui.root(),"-")->parent;
        auto* mprev=child_at(controls,43,189,104,104);
        auto* mnext=child_at(controls,319,189,104,104);
        ui.HandleButton(0); ui.HandleButton(1); click(mprev); click(mnext);
        auto* play=child_at(controls,177,185,112,112); assert(play->callback); click(play);
        click(button(ui.root(),"-")); click(button(ui.root(),"+"));
        assert((calls==std::vector<std::string>{"activate","ppt-prev","ppt-next","ppt-prev","ppt-next",
                                              "media-prev","media-next","media-prev","media-next","play","down","up"}));
        assert(haptics==7);
        ui.HandleButton(2); assert(!visible(prev) && !visible(play)); check_mode(ui.root(),2);
        click(play); assert(calls.size()==12);
        auto* swipe_up=button_at(ui.root(),43,189,104,104); auto* swipe_down=button_at(ui.root(),319,189,104,104);
        auto* swipe_pause=button_at(ui.root(),177,185,112,112);
        ui.HandleButton(0); ui.HandleButton(1); click(swipe_up); click(swipe_pause); click(swipe_down);
        assert((std::vector<std::string>(calls.end()-5,calls.end())==std::vector<std::string>{"swipe-up","swipe-down","swipe-up","swipe-pause","swipe-down"}));
        assert(haptics==12);
        ui.HandleButton(2); assert(visible(prev) && !visible(swipe_up)); check_mode(ui.root(),0);
        click(toggle); assert(visible(play)); check_mode(ui.root(),1);
        click(toggle); assert(visible(swipe_up)); check_mode(ui.root(),2);
        click(toggle); assert(visible(prev)); check_mode(ui.root(),0);
        accept=false; click(next); assert(label(ui.root(),"Not sent. Try again."));
        click(button(ui.root(),"...")); const auto count=calls.size();
        ui.HandleButton(0); ui.HandleButton(1); ui.HandleButton(2); click(next); assert(calls.size()==count);
        click(button(ui.root(),"Back")); assert(visible(prev));
        lv_obj_add_flag(screen,LV_OBJ_FLAG_HIDDEN);
        ui.HandleButton(0); click(next); assert(calls.size()==count);
        lv_obj_remove_flag(screen,LV_OBJ_FLAG_HIDDEN);
        ui.Close(); assert(timer->paused && calls.back()=="deactivate" && pointer.waits>0);
        const auto closed=calls.size(); click(next); ui.HandleButton(0); assert(calls.size()==closed);
        assert(haptics==12);
    } else if (test=="start-failure") {
        assert(label(ui.root(),"Start failed. Tap Retry.") && label(ui.root(),"Retry"));
        assert(!label(ui.root(),"Hold A+B: Home"));
        click(button(ui.root(),"Retry"));
        assert(calls.back()=="activate" && label(ui.root(),"Start failed. Try again."));
        now+=2999; tick(); assert(label(ui.root(),"Start failed. Try again."));
        ++now; tick(); assert(!label(ui.root(),"Start failed. Try again."));
        assert(label(ui.root(),"Hold A+B: Home"));
        accept=true; click(button(ui.root(),"Retry"));
        assert(calls.back()=="activate" && label(ui.root(),"Start requested. Then tap Pair."));
    } else if (test=="transitions") {
        state=State::Advertising; tick();
        assert(label(ui.root(),"Pair") && !label(ui.root(),"PPT"));
        const int before_connect=pointer.waits;
        state=State::Connected; tick();
        assert(pointer.waits==before_connect+1 && keypad.waits==0);
        assert(label(ui.root(),"PPT") && !label(ui.root(),"Pair"));
        auto* toggle=label(ui.root(),"PPT")->parent;
        auto* prev=button_at(ui.root(),58,177,158,158);
        auto* next=button_at(ui.root(),250,177,158,158);
        auto* menu=button(ui.root(),"...");
        const int before_menu=pointer.waits; click(menu);
        assert(pointer.waits==before_menu+1 && label(ui.root(),"Device settings"));
        assert(!label(ui.root(),"PPT") && !visible(prev));
        const auto n=calls.size();
        click(toggle); click(prev); click(next);
        ui.HandleButton(0); ui.HandleButton(1); ui.HandleButton(2);
        assert(calls.size()==n);
        const int before_back=pointer.waits; click(button(ui.root(),"Back"));
        assert(pointer.waits==before_back+1 && visible(prev)); check_mode(ui.root(),false);
        state=State::Connecting; tick();
        assert(label(ui.root(),"Connecting") && !visible(prev));
        const auto disconnected=calls.size(); click(prev); click(toggle);
        assert(calls.size()==disconnected && !label(ui.root(),"PPT"));
        state=State::Connected; tick();
        assert(visible(prev)); check_mode(ui.root(),false);
        lv_obj_add_flag(screen,LV_OBJ_FLAG_HIDDEN);
        state=State::Advertising; tick();
        assert(!label(ui.root(),"Waiting for known host"));
        click(prev); ui.HandleButton(0); assert(calls.size()==disconnected);
        lv_obj_remove_flag(screen,LV_OBJ_FLAG_HIDDEN); tick();
        assert(label(ui.root(),"Waiting for known host") && !visible(prev));
        ui.Close(); const auto closed=calls.size(); ui.Close();
        assert(timer->paused && calls.size()==closed && calls.back()=="deactivate");
        ui.Open(); assert(!timer->paused && calls.back()=="activate");
        lv_obj_remove_flag(ui.root(),LV_OBJ_FLAG_HIDDEN); tick();
        assert(label(ui.root(),"Waiting for known host"));
    } else if (test=="background") {
        state=State::Connected; tick();
        auto* next=button_at(ui.root(),250,177,158,158);
        auto* menu=button(ui.root(),"...");
        pairing=true;
        ui.Close();
        assert(!active && !pairing && state==State::Connected && timer->paused);
        assert(calls.back()=="deactivate");
        const auto closed=calls.size();
        click(next); click(menu); ui.HandleButton(0); ui.HandleButton(1); ui.HandleButton(2);
        assert(calls.size()==closed);
        ui.Open(); assert(active && calls.back()=="activate" && state==State::Connected);
        lv_obj_remove_flag(ui.root(),LV_OBJ_FLAG_HIDDEN);
        assert(label(ui.root(),"Connected"));
        ui.HandleButton(1); assert(calls.back()=="ppt-next");
        ui.Close(); Stop(); state=State::Stopped;
        const auto stopped=calls.size();
        ui.Open(); lv_obj_remove_flag(ui.root(),LV_OBJ_FLAG_HIDDEN);
        assert(!active && label(ui.root(),"Error - restart device") && calls.size()==stopped);
        click(button(ui.root(),"Restart"));
        assert(!active && terminal && calls.size()==stopped && label(ui.root(),"Restart device first"));
    } else if (test=="stale-connection-action") {
        state=State::Advertising; tick();
        auto* pair=button(ui.root(),"Pair");
        const auto before=calls.size();
        state=State::Connecting; // No timer tick before the tap.
        click(pair);
        assert(calls.size()==before && label(ui.root(),"Disconnect"));
        click(button(ui.root(),"Disconnect"));
        assert(calls.size()==before+1 && calls.back()=="disconnect");
        state=State::Connected; tick();
        click(button(ui.root(),"..."));
        auto* disconnect=button(ui.root(),"Disconnect");
        const auto after_disconnect=calls.size();
        state=State::Advertising; // The settings label is still Disconnect.
        click(disconnect);
        assert(calls.size()==after_disconnect && label(ui.root(),"Pair"));
        click(button(ui.root(),"Pair"));
        assert(calls.size()==after_disconnect+1 && calls.back()=="pair");
    } else if (test=="disconnect-failure") {
        state=State::Connected; tick();
        click(button(ui.root(),"..."));
        auto* disconnect=button(ui.root(),"Disconnect");
        accept=false; click(disconnect);
        assert(calls.back()=="disconnect" && label(ui.root(),"Busy. Try again."));
        accept=true; click(disconnect);
        assert(calls.back()=="disconnect" && label(ui.root(),"Disconnect requested"));
        state=State::Advertising; tick();
        assert(label(ui.root(),"Pair")); click(button(ui.root(),"Pair"));
        assert(calls.back()=="pair" && label(ui.root(),"Pairing requested"));
    } else if (test=="localization") {
#if CONFIG_LANGUAGE_ZH_CN
        const auto* font20 = &font_stopwatch_weather_20;
        const auto* font30 = &font_stopwatch_weather_30;
#else
        const auto* font20 = &font_noto_sans_basic_20_4;
        const auto* font30 = &font_noto_sans_basic_30_4;
#endif
        auto check=[&](const char* text,const lv_font_t* font) {
            auto* found=label(ui.root(),text); assert(found && found->font==font); return found;
        };
        check(EXPECT_TEXT("Stopped", "已停止"),font20);
        check(EXPECT_TEXT("Connect a device", "连接设备"),font30);
        check(EXPECT_TEXT("Start the remote, then pair", "启动遥控后配对"),font20);
        check(EXPECT_TEXT("Retry", "重试"),font20);
        check(EXPECT_TEXT("Hold A+B: Home", "长按A+B: 返回主页"),font20);
        state=State::Advertising; tick();
        check(EXPECT_TEXT("Waiting for known host", "等待已配对主机"),font20);
        check(EXPECT_TEXT("Pair from your host's\nBluetooth settings", "在主机蓝牙设置中配对"),font20);
        click(button(ui.root(),EXPECT_TEXT("Pair", "配对")));
        check(EXPECT_TEXT("Pairing requested", "已请求配对"),font20);
        pairing=true; tick();
        check(EXPECT_TEXT("Pairing open (60 sec)", "配对开放中(60秒)"),font20);
        check(EXPECT_TEXT("Pairing open", "配对开放中"),font30);
        check(EXPECT_TEXT("Select Stopwatch Remote\nin Bluetooth settings", "在蓝牙设置中选择\nStopwatch Remote"),font20);
        pairing=false; repeat_rejected=true; tick();
        check(EXPECT_TEXT("Repeat pairing rejected", "重复配对被拒绝"),font20);
        check(EXPECT_TEXT("Open settings to clear bonds", "请在设置中清除配对记录"),font20);
        repeat_rejected=false; tick();
        state=State::Connecting; tick();
        check(EXPECT_TEXT("Connected - not ready", "已连接，未就绪"),font20);
        check(EXPECT_TEXT("Connecting", "连接中"),font30);
        check(EXPECT_TEXT("Waiting for host to be ready", "等待主机就绪"),font20);
        ui.HandleButton(2); check(EXPECT_TEXT("Connect a host first", "请先连接主机"),font20);
        state=State::Connected; tick();
        check(EXPECT_TEXT("Connected", "已连接"),font20);
        check("PPT",font20); check(EXPECT_TEXT("Media", "媒体"),font20);
        assert(!label(ui.root(),EXPECT_TEXT("Prev", "上一页")) && !label(ui.root(),EXPECT_TEXT("Next", "下一页")));
        now+=3000; tick();
        check(EXPECT_TEXT("A/B: prev/next   Double B: mode", "A/B: 上一/下一  双击B: 切换"),font20);
        assert(label(ui.root(),EXPECT_TEXT("A/B: prev/next   Double B: mode", "A/B: 上一/下一  双击B: 切换"))->long_mode==LV_LABEL_LONG_SCROLL_CIRCULAR);
        click(label(ui.root(),"PPT")->parent);
        check(EXPECT_TEXT("Volume", "音量"),font20);
        auto* controls=button(ui.root(),"-")->parent;
        accept=false; click(child_at(controls,319,189,104,104));
        check(EXPECT_TEXT("Not sent. Try again.", "发送失败，请重试"),font20);
        accept=true; click(label(ui.root(),"PPT")->parent);
        check(EXPECT_TEXT("Swipe", "滑动"),font20);
        assert(!label(ui.root(),EXPECT_TEXT("Up", "上")));
        assert(!label(ui.root(),EXPECT_TEXT("Pause", "暂停")));
        assert(!label(ui.root(),EXPECT_TEXT("Down", "下")));
        now+=3000; tick();
        check(EXPECT_TEXT("A/B: up/down  Center: tap  Double B: mode", "A/B: 上/下  中: 点击  双击B: 切换"),font20);
        accept=false;
        click(button(ui.root(),"..."));
        check(EXPECT_TEXT("Device settings", "设备设置"),font30);
        check(EXPECT_TEXT("Clear all bonds", "清除所有配对"),font20);
        check(EXPECT_TEXT("BLE may stay connected after leaving", "离开页面后蓝牙可能保持连接"),font20);
        click(button(ui.root(),EXPECT_TEXT("Disconnect", "断开")));
        check(EXPECT_TEXT("Busy. Try again.", "忙，请重试"),font20);
        accept=true; click(button(ui.root(),EXPECT_TEXT("Disconnect", "断开")));
        auto* notice=check(EXPECT_TEXT("Disconnect requested", "已请求断开"),font20);
        assert(notice->y==397);
        click(button(ui.root(),EXPECT_TEXT("Back", "返回")));
        assert(notice->y==377);
        state=State::Error; tick();
        check(EXPECT_TEXT("Error - tap Retry", "出错，请点重试"),font20);
        check(EXPECT_TEXT("Connection error", "连接出错"),font30);
        check(EXPECT_TEXT("Tap Retry to start again", "点重试以重新启动"),font20);
        click(button(ui.root(),EXPECT_TEXT("Retry", "重试")));
        check(EXPECT_TEXT("Start requested. Then tap Pair.", "已请求启动，请再点配对"),font20);
        terminal=true; tick();
        check(EXPECT_TEXT("Error - restart device", "出错，请重启设备"),font20);
        check(EXPECT_TEXT("Restart the device", "请重启设备"),font20);
        click(button(ui.root(),EXPECT_TEXT("Restart", "重启")));
        check(EXPECT_TEXT("Restart device first", "请先重启设备"),font20);
    } else assert(false);
}
'''


@unittest.skipUnless(COMPILER, "requires a host C++ compiler")
class StopwatchBleRemoteUiTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="stopwatch-ble-ui-")
        cls.addClassCleanup(cls.tmp.cleanup)
        tmp = pathlib.Path(cls.tmp.name)
        (tmp / "sdkconfig.h").write_text(
            "#define CONFIG_STOPWATCH_LOCAL_APPS 1\n#define CONFIG_STOPWATCH_BLE_REMOTE 1\n", encoding="utf-8")
        (tmp / "lvgl.h").write_text(LVGL, encoding="utf-8")
        cls.binaries = {}
        for locale, define in (("en", "CONFIG_LANGUAGE_EN_US"), ("zh", "CONFIG_LANGUAGE_ZH_CN")):
            binary = tmp / f"ble-ui-{locale}.exe"
            result = subprocess.run([COMPILER, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                     f"-D{define}=1", "-I", str(tmp), "-I", str(BOARD),
                                     "-x", "c++", "-", "-o", str(binary)],
                                    input=DRIVER, text=True, encoding="utf-8", errors="replace",
                                    capture_output=True, timeout=60)
            if result.returncode:
                raise AssertionError(result.stdout + result.stderr)
            cls.binaries[locale] = binary

    def run_case(self, name, locale="en"):
        result = subprocess.run([str(self.binaries[locale]), name], capture_output=True,
                                text=True, encoding="utf-8", errors="replace", timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_english_and_simplified_chinese_text_and_fonts(self):
        for locale in ("en", "zh"):
            with self.subTest(locale=locale):
                self.run_case("localization", locale)

    def test_pair_window_status_disconnect_retry_and_rejection(self):
        self.run_case("pairing")

    def test_repeat_pairing_diagnostic_does_not_clear_bonds(self):
        self.run_case("repeat-diagnostic")

    def test_repeat_pairing_diagnostic_on_unsupported_sdk(self):
        for locale in ("en", "zh"):
            with self.subTest(locale=locale):
                self.run_case("repeat-unsupported", locale)

    def test_clear_requires_confirmation_and_reports_result(self):
        self.run_case("clear-unavailable")

    def test_reopening_error_never_retries_activation(self):
        self.run_case("error-reopen")

    def test_retryable_error_retry_and_reopen(self):
        self.run_case("retryable-error")

    def test_reset_invalidates_a_stale_retry_button(self):
        self.run_case("retry-reset-race")

    def test_status_row_in_both_locales_and_connection_states(self):
        for locale in ("en", "zh"):
            with self.subTest(locale=locale):
                self.run_case("status-geometry", locale)

    def test_mode_changes_cancel_pending_keys_but_redraws_do_not(self):
        for locale in ("en", "zh"):
            with self.subTest(locale=locale):
                self.run_case("mode-cancellation", locale)

    def test_swipe_readiness_is_independent_and_updates_on_mode_change(self):
        for locale in ("en", "zh"):
            with self.subTest(locale=locale):
                self.run_case("swipe-readiness", locale)

    def test_settings_without_diagnostic_in_both_locales(self):
        for locale in ("en", "zh"):
            with self.subTest(locale=locale):
                self.run_case("settings-without-diagnostic", locale)

    def test_haptic_preference_and_successful_commands_in_both_locales(self):
        for locale in ("en", "zh"):
            with self.subTest(locale=locale):
                self.run_case("haptics", locale)

    def test_geometry_alignment_and_volume_targets_in_both_locales(self):
        for locale in ("en", "zh"):
            with self.subTest(locale=locale):
                self.run_case("geometry", locale)

    def test_buttons_and_touch_respect_mode_connection_visibility_and_close(self):
        self.run_case("input")

    def test_start_and_retry_failures_notice_expiration(self):
        self.run_case("start-failure")

    def test_view_transitions_pointer_release_hidden_callbacks_and_reopen(self):
        self.run_case("transitions")

    def test_background_connection_reopen_hidden_controls_and_terminal_stop(self):
        self.run_case("background")

    def test_stale_connection_action_refreshes_without_executing(self):
        self.run_case("stale-connection-action")

    def test_manage_connection_rejects_disconnect_then_pairs(self):
        self.run_case("disconnect-failure")
