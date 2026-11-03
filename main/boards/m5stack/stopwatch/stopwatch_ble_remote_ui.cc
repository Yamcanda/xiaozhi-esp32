#include "sdkconfig.h"

#if CONFIG_STOPWATCH_LOCAL_APPS && CONFIG_STOPWATCH_BLE_REMOTE

#include "stopwatch_ble_remote_ui.h"

#include <cstring>

LV_FONT_DECLARE(font_noto_sans_basic_20_4);
LV_FONT_DECLARE(font_noto_sans_basic_30_4);
#if CONFIG_LANGUAGE_ZH_CN
extern "C" {
LV_FONT_DECLARE(font_stopwatch_weather_20);
LV_FONT_DECLARE(font_stopwatch_weather_30);
}
#endif

namespace {
#if CONFIG_LANGUAGE_ZH_CN
#define BLE_TEXT(english, chinese) chinese
const lv_font_t* const kFont20 = &font_stopwatch_weather_20;
const lv_font_t* const kFont30 = &font_stopwatch_weather_30;
constexpr int kModeLabelY = 11;
constexpr int kStatusLabelY = 58;
#else
#define BLE_TEXT(english, chinese) english
const lv_font_t* const kFont20 = &font_noto_sans_basic_20_4;
const lv_font_t* const kFont30 = &font_noto_sans_basic_30_4;
constexpr int kModeLabelY = 13;
constexpr int kStatusLabelY = 59;
#endif

constexpr uint32_t kBackground = 0x0D1510;
constexpr uint32_t kPanel = 0x202C22;
constexpr uint32_t kVolumeButton = 0x2A3A2C;
constexpr uint32_t kPressed = 0x354B36;
constexpr uint32_t kGreen = 0xC8F4A1;
constexpr uint32_t kInk = 0x172819;
constexpr uint32_t kText = 0xF0F8EC;
constexpr uint32_t kMuted = 0xA8B9A7;
constexpr uint32_t kAmber = 0xE5B66C;

void Hidden(lv_obj_t* object, bool hidden) {
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN) == hidden) {
        return;
    }
    if (hidden) {
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
    }
}

void Text(lv_obj_t* label, const char* text) {
    if (std::strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

lv_obj_t* Panel(lv_obj_t* parent, int x, int y, int width, int height, uint32_t color, int radius) {
    auto* panel = lv_obj_create(parent);
    lv_obj_remove_style_all(panel);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, width, height);
    lv_obj_set_style_radius(panel, radius, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    return panel;
}

lv_obj_t* Label(lv_obj_t* parent, const char* text, int x, int y, int width, const lv_font_t* font,
                uint32_t color = kText) {
    auto* label = lv_label_create(parent);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(label, font, 0);
    lv_label_set_text(label, text);
    lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

// Static points are required because LVGL retains the point array.
void Icon(lv_obj_t* parent, const lv_point_precise_t* points, int count, int x, int y,
          uint32_t color) {
    auto* line = lv_line_create(parent);
    lv_line_set_points(line, points, count);
    lv_obj_set_pos(line, x, y);
    lv_obj_set_style_line_color(line, lv_color_hex(color), 0);
    lv_obj_set_style_line_width(line, 4, 0);
    lv_obj_set_style_line_rounded(line, true, 0);
    lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE);
}

constexpr lv_point_precise_t kLeft[] = {{24, 2}, {4, 20}, {24, 38}};
constexpr lv_point_precise_t kRight[] = {{4, 2}, {24, 20}, {4, 38}};
constexpr lv_point_precise_t kUp[] = {{2, 24}, {20, 4}, {38, 24}};
constexpr lv_point_precise_t kDown[] = {{2, 4}, {20, 24}, {38, 4}};
constexpr lv_point_precise_t kTrackLeft[] = {{24, 3}, {5, 17}, {24, 31}, {24, 3}};
constexpr lv_point_precise_t kTrackRight[] = {{5, 3}, {24, 17}, {5, 31}, {5, 3}};
constexpr lv_point_precise_t kBar[] = {{2, 3}, {2, 31}};
constexpr lv_point_precise_t kPlay[] = {{3, 2}, {24, 17}, {3, 32}, {3, 2}};
constexpr lv_point_precise_t kPause[] = {{2, 2}, {2, 32}};
constexpr lv_point_precise_t kBluetooth[] = {{17, 1},  {17, 49}, {32, 37}, {2, 13}, {32, 37},
                                             {17, 49}, {17, 1},  {32, 13}, {2, 37}};
}  // namespace

lv_obj_t* StopwatchBleRemoteUi::Button(lv_obj_t* parent, Action action, const char* text, int x,
                                       int y, int width, int height, bool primary) {
    auto* button = lv_button_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_radius(button, height / 2, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(primary ? kGreen : kPanel), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(primary ? 0xDFFFBE : kPressed),
                              LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_t* label = nullptr;
    if (text != nullptr) {
        label = Label(button, text, 0, 0, width - 8, kFont20, primary ? kInk : kText);
        lv_obj_center(label);
    }
    lv_obj_add_event_cb(button, Clicked, LV_EVENT_CLICKED, this);
    buttons_[static_cast<int>(action)] = button;
    return label;
}

void StopwatchBleRemoteUi::Setup(lv_obj_t* parent) {
    if (root_ != nullptr) {
        return;
    }
    root_ = Panel(parent, 0, 0, 466, 466, kBackground, 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_CLICKABLE);

    status_dot_ = Panel(root_, 89, 69, 9, 9, kAmber, 5);
    status_ = Label(root_, BLE_TEXT("Starting...", "启动中..."), 105, kStatusLabelY, 200, kFont20,
                    kMuted);
    lv_obj_set_style_text_align(status_, LV_TEXT_ALIGN_LEFT, 0);
    // Long status messages stay on this row and scroll rather than wrapping into the page.
    lv_label_set_long_mode(status_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    Button(root_, Action::Menu, "...", 315, 51, 52, 44);

    remote_ = Panel(root_, 0, 0, 466, 466, kBackground, 0);
    // The transparent page must not cover the persistent status line or menu.
    lv_obj_set_style_bg_opa(remote_, 0, 0);
    Button(remote_, Action::ToggleMode, nullptr, 98, 101, 270, 54);
    auto* toggle = buttons_[static_cast<int>(Action::ToggleMode)];
    mode_indicator_ = Panel(toggle, 4, 4, 87, 46, kGreen, 23);
    mode_ppt_label_ = Label(toggle, "PPT", 4, kModeLabelY, 87, kFont20, kInk);
    mode_media_label_ =
        Label(toggle, BLE_TEXT("Media", "媒体"), 91, kModeLabelY, 87, kFont20, kMuted);
    mode_swipe_label_ =
        Label(toggle, BLE_TEXT("Swipe", "滑动"), 178, kModeLabelY, 88, kFont20, kMuted);

    ppt_ = Panel(remote_, 0, 0, 466, 466, kBackground, 0);
    lv_obj_set_style_bg_opa(ppt_, 0, 0);
    Button(ppt_, Action::PptPrevious, nullptr, 58, 177, 158, 158);
    Button(ppt_, Action::PptNext, nullptr, 250, 177, 158, 158, true);
    Icon(buttons_[static_cast<int>(Action::PptPrevious)], kLeft, 3, 65, 59, kText);
    Icon(buttons_[static_cast<int>(Action::PptNext)], kRight, 3, 65, 59, kInk);

    media_controls_ = Panel(remote_, 0, 0, 466, 466, kBackground, 0);
    lv_obj_set_style_bg_opa(media_controls_, 0, 0);
    Button(media_controls_, Action::MediaPrevious, nullptr, 43, 189, 104, 104);
    Button(media_controls_, Action::PlayPause, nullptr, 177, 185, 112, 112, true);
    Button(media_controls_, Action::MediaNext, nullptr, 319, 189, 104, 104);
    Icon(buttons_[static_cast<int>(Action::MediaPrevious)], kTrackLeft, 4, 41, 35, kText);
    Icon(buttons_[static_cast<int>(Action::MediaPrevious)], kBar, 2, 37, 35, kText);
    Icon(buttons_[static_cast<int>(Action::MediaNext)], kTrackRight, 4, 34, 35, kText);
    Icon(buttons_[static_cast<int>(Action::MediaNext)], kBar, 2, 63, 35, kText);
    Icon(buttons_[static_cast<int>(Action::PlayPause)], kPlay, 4, 32, 39, kInk);
    Icon(buttons_[static_cast<int>(Action::PlayPause)], kPause, 2, 65, 39, kInk);
    Icon(buttons_[static_cast<int>(Action::PlayPause)], kPause, 2, 74, 39, kInk);
    // HID does not report host playback state; the play/pause icon is deliberately neutral.
    Panel(media_controls_, 101, 309, 264, 64, kPanel, 32);
    auto* volume_down = Button(media_controls_, Action::VolumeDown, "-", 101, 309, 80, 64);
    lv_obj_set_style_bg_color(lv_obj_get_parent(volume_down), lv_color_hex(kVolumeButton), 0);
    lv_obj_set_style_text_font(volume_down, kFont30, 0);
    Label(media_controls_, BLE_TEXT("Volume", "音量"), 185, 330, 96, kFont20, kMuted);
    auto* volume_up = Button(media_controls_, Action::VolumeUp, "+", 285, 309, 80, 64);
    lv_obj_set_style_bg_color(lv_obj_get_parent(volume_up), lv_color_hex(kVolumeButton), 0);
    lv_obj_set_style_text_font(volume_up, kFont30, 0);
    swipe_controls_ = Panel(remote_, 0, 0, 466, 466, kBackground, 0);
    lv_obj_set_style_bg_opa(swipe_controls_, 0, 0);
    Button(swipe_controls_, Action::SwipeUp, nullptr, 43, 189, 104, 104);
    Button(swipe_controls_, Action::SwipePause, nullptr, 177, 185, 112, 112, true);
    Button(swipe_controls_, Action::SwipeDown, nullptr, 319, 189, 104, 104);
    Icon(buttons_[static_cast<int>(Action::SwipeUp)], kUp, 3, 32, 38, kText);
    // Preserve the existing icon; this control requests a center-screen tap,
    // which does not necessarily pause playback on the host.
    Icon(buttons_[static_cast<int>(Action::SwipePause)], kPause, 2, 48, 39, kInk);
    Icon(buttons_[static_cast<int>(Action::SwipePause)], kPause, 2, 60, 39, kInk);
    Icon(buttons_[static_cast<int>(Action::SwipeDown)], kDown, 3, 32, 38, kText);
    remote_hint_ =
        Label(remote_, BLE_TEXT("A/B: prev/next   Double B: mode", "A/B: 上一/下一  双击B: 切换"),
              88, 379, 290, kFont20, kMuted);
    lv_label_set_long_mode(remote_hint_, LV_LABEL_LONG_SCROLL_CIRCULAR);

    pair_view_ = Panel(root_, 0, 0, 466, 466, kBackground, 0);
    lv_obj_set_style_bg_opa(pair_view_, 0, 0);
    auto* pair_icon = Panel(pair_view_, 196, 108, 74, 74, 0x253627, 37);
    Icon(pair_icon, kBluetooth, 9, 20, 12, kGreen);
    pair_title_ =
        Label(pair_view_, BLE_TEXT("Connect a device", "连接设备"), 63, 197, 340, kFont30);
    pair_description_ = Label(
        pair_view_, BLE_TEXT("Pair from your host's\nBluetooth settings", "在主机蓝牙设置中配对"),
        63, 244, 340, kFont20, kMuted);
    pair_label_ =
        Button(pair_view_, Action::Pair, BLE_TEXT("Pair", "配对"), 130, 319, 206, 50, true);
    pair_hint_ = Label(pair_view_, BLE_TEXT("Hold A+B: Home", "长按A+B: 返回主页"), 83, 389, 300,
                       kFont20, kMuted);

    settings_view_ = Panel(root_, 0, 0, 466, 466, kBackground, 0);
    lv_obj_set_style_bg_opa(settings_view_, 0, 0);
    Label(settings_view_, BLE_TEXT("Device settings", "设备设置"), 73, 96, 320, kFont30);
    manage_label_ = Button(settings_view_, Action::ManageConnection, BLE_TEXT("Pair", "配对"), 88,
                           144, 290, 44);
    Button(settings_view_, Action::ClearBonds, BLE_TEXT("Clear all bonds", "清除所有配对"), 88, 196,
           290, 44);
    haptic_label_ = Button(settings_view_, Action::ToggleHaptics,
                           BLE_TEXT("Haptics: Off", "触觉反馈: 关"), 88, 248, 290, 44);
    Button(settings_view_, Action::Back, BLE_TEXT("Back", "返回"), 88, 300, 290, 44);
    recovery_status_ = Label(settings_view_, "", 73, 351, 320, kFont20, kMuted);
    lv_label_set_long_mode(recovery_status_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    settings_hint_ = Label(settings_view_, BLE_TEXT("Hold A+B: Home", "长按A+B: 返回主页"), 83, 397,
                           300, kFont20, kMuted);

    confirm_view_ = Panel(root_, 0, 0, 466, 466, kBackground, 0);
    // Preserve the status row; block background taps during confirmation.
    lv_obj_set_style_bg_opa(confirm_view_, 0, 0);
    Label(confirm_view_, BLE_TEXT("Clear all BLE bonds?", "清除所有蓝牙配对?"), 53, 105, 360,
          kFont20);
    Label(confirm_view_,
          BLE_TEXT("All BLE pairing and privacy data\nwill be logically removed on restart.\nAll "
                   "hosts must pair again.",
                   "重启后清除所有蓝牙\n配对及隐私数据\n所有主机需重新配对"),
          53, 145, 360, kFont20, kMuted);
    // This transparent layer sits above the persistent menu and absorbs its taps.
    auto* confirm_menu_guard = Panel(confirm_view_, 315, 51, 52, 44, kBackground, 22);
    lv_obj_set_style_bg_opa(confirm_menu_guard, 0, 0);
    lv_obj_add_flag(confirm_menu_guard, LV_OBJ_FLAG_CLICKABLE);
    Button(confirm_view_, Action::ConfirmClear, BLE_TEXT("Confirm", "确认"), 88, 260, 290, 50,
           true);
    Button(confirm_view_, Action::CancelClear, BLE_TEXT("Cancel", "取消"), 88, 325, 290, 50);

    notice_ = Label(root_, "", 70, 377, 326, kFont20, kGreen);
    Hidden(notice_, true);
    Hidden(root_, true);
    SetMode(Mode::Ppt);
    timer_ = lv_timer_create(Tick, 250, this);
    lv_timer_pause(timer_);
}

void StopwatchBleRemoteUi::Open() {
    if (root_ == nullptr || active_) {
        return;
    }
    active_ = true;
    notice_active_ = false;
    Hidden(notice_, true);
    Hidden(remote_hint_, false);
    Hidden(pair_hint_, false);
    Hidden(settings_hint_, false);
    settings_ = false;
    confirming_clear_ = false;
    SetMode(Mode::Ppt);
    if (StopwatchBleRemote::GetRecovery() == StopwatchBleRemote::Recovery::Retry) {
        backend_active_ = StopwatchBleRemote::Activate();
        if (!backend_active_) {
            Notice(BLE_TEXT("Start failed. Tap Retry.", "启动失败，请点重试"));
        }
    }
    Update();
    lv_timer_resume(timer_);
}

void StopwatchBleRemoteUi::Close() {
    if (!active_) {
        return;
    }
    active_ = false;
    lv_timer_pause(timer_);
    StopwatchBleRemote::Deactivate();
    backend_active_ = false;
    Hidden(root_, true);
    WaitPointers();
}

void StopwatchBleRemoteUi::SetMode(Mode mode) {
    if (mode_ != mode) {
        StopwatchBleRemote::CancelPendingKeys();
    }
    mode_ = mode;
    const int indicator_x = mode == Mode::Ppt ? 4 : mode == Mode::Media ? 91 : 178;
    lv_obj_set_pos(mode_indicator_, indicator_x, 4);
    lv_obj_set_style_text_color(mode_ppt_label_, lv_color_hex(mode == Mode::Ppt ? kInk : kMuted),
                                0);
    lv_obj_set_style_text_color(mode_media_label_,
                                lv_color_hex(mode == Mode::Media ? kInk : kMuted), 0);
    lv_obj_set_style_text_color(mode_swipe_label_,
                                lv_color_hex(mode == Mode::Swipe ? kInk : kMuted), 0);
    Hidden(ppt_, mode != Mode::Ppt);
    Hidden(media_controls_, mode != Mode::Media);
    Hidden(swipe_controls_, mode != Mode::Swipe);
    Text(remote_hint_, mode == Mode::Swipe ? BLE_TEXT("A/B: up/down  Center: tap  Double B: mode",
                                                      "A/B: 上/下  中: 点击  双击B: 切换")
                                           : BLE_TEXT("A/B: prev/next   Double B: mode",
                                                      "A/B: 上一/下一  双击B: 切换"));
}

void StopwatchBleRemoteUi::NextMode() {
    SetMode(mode_ == Mode::Ppt ? Mode::Media : mode_ == Mode::Media ? Mode::Swipe : Mode::Ppt);
    Update();
}

void StopwatchBleRemoteUi::RenderViews() {
    Hidden(remote_, settings_ || state_ != StopwatchBleRemote::State::Connected);
    Hidden(pair_view_, settings_ || state_ == StopwatchBleRemote::State::Connected);
    Hidden(settings_view_, !settings_ || confirming_clear_);
    Hidden(confirm_view_, !settings_ || !confirming_clear_);
    // Keep the notice below the settings status and replace the bottom hint.
    lv_obj_set_pos(notice_, 70, settings_ ? 397 : 377);
    Hidden(notice_, !notice_active_);
}

void StopwatchBleRemoteUi::SetSettings(bool settings) {
    settings_ = settings;
    confirming_clear_ = false;
    RenderViews();
    WaitPointers();
}

void StopwatchBleRemoteUi::Notice(const char* text) {
    Text(notice_, text);
    Hidden(notice_, false);
    Hidden(remote_hint_, true);
    Hidden(pair_hint_, true);
    Hidden(settings_hint_, true);
    notice_tick_ = lv_tick_get();
    notice_active_ = true;
}

StopwatchBleRemoteUi::ConnectionAction StopwatchBleRemoteUi::CurrentConnectionAction() const {
    if (backend_active_ && StopwatchBleRemote::HasConnection()) {
        return ConnectionAction::Disconnect;
    }
    if (StopwatchBleRemote::GetRecovery() == StopwatchBleRemote::Recovery::RestartRequired) {
        return ConnectionAction::Restart;
    }
    const auto state = StopwatchBleRemote::GetState();
    if (backend_active_ && state == StopwatchBleRemote::State::Advertising) {
        return ConnectionAction::Pair;
    }
    return ConnectionAction::Retry;
}

void StopwatchBleRemoteUi::Update() {
    const auto state = StopwatchBleRemote::GetState();
    const bool pairing = StopwatchBleRemote::IsPairing();
    // Connected can reflect a different report's subscription. This snapshot
    // is only a local readiness indication, not a reservation or delivery proof.
    const bool swipe_unready = state == StopwatchBleRemote::State::Connected &&
                               mode_ == Mode::Swipe && !StopwatchBleRemote::IsSwipeReady();
    lv_obj_set_style_bg_color(
        status_dot_,
        lv_color_hex(state == StopwatchBleRemote::State::Connected && !swipe_unready ? kGreen
                                                                                     : kAmber),
        0);
    if (state_ != state) {
        state_ = state;
        RenderViews();
        WaitPointers();
    } else {
        RenderViews();
    }
    connection_action_ = CurrentConnectionAction();
    const char* action =
        connection_action_ == ConnectionAction::Disconnect ? BLE_TEXT("Disconnect", "断开")
        : connection_action_ == ConnectionAction::Restart  ? BLE_TEXT("Restart", "重启")
        : connection_action_ == ConnectionAction::Pair     ? BLE_TEXT("Pair", "配对")
                                                           : BLE_TEXT("Retry", "重试");
    Text(pair_label_, action);
    Text(manage_label_, action);
    const char* status = BLE_TEXT("Unavailable", "不可用");
    const char* title = BLE_TEXT("Connect a device", "连接设备");
    const char* description =
        BLE_TEXT("Pair from your host's\nBluetooth settings", "在主机蓝牙设置中配对");
    switch (state) {
        case StopwatchBleRemote::State::Stopped:
            status = BLE_TEXT("Stopped", "已停止");
            description = BLE_TEXT("Start the remote, then pair", "启动遥控后配对");
            break;
        case StopwatchBleRemote::State::Advertising:
            status = pairing ? BLE_TEXT("Pairing open (60 sec)", "配对开放中(60秒)")
                             : BLE_TEXT("Waiting for known host", "等待已配对主机");
            if (pairing) {
                title = BLE_TEXT("Pairing open", "配对开放中");
                description = BLE_TEXT("Select Stopwatch Remote\nin Bluetooth settings",
                                       "在蓝牙设置中选择\nStopwatch Remote");
            }
            break;
        case StopwatchBleRemote::State::Connecting:
            status = BLE_TEXT("Connected - not ready", "已连接，未就绪");
            title = BLE_TEXT("Connecting", "连接中");
            description = BLE_TEXT("Waiting for host to be ready", "等待主机就绪");
            break;
        case StopwatchBleRemote::State::Connected:
            status = swipe_unready ? BLE_TEXT("Connected - not ready", "已连接，未就绪")
                                   : BLE_TEXT("Connected", "已连接");
            break;
        case StopwatchBleRemote::State::Error:
            status = BLE_TEXT("Error - tap Retry", "出错，请点重试");
            title = BLE_TEXT("Connection error", "连接出错");
            description = BLE_TEXT("Tap Retry to start again", "点重试以重新启动");
            break;
    }
    if (state != StopwatchBleRemote::State::Connected &&
        StopwatchBleRemote::RepeatPairingRejected()) {
        status = BLE_TEXT("Repeat pairing rejected", "重复配对被拒绝");
        title = BLE_TEXT("Connection error", "连接出错");
        description = StopwatchBleRemote::ClearBondsSupported()
                          ? BLE_TEXT("Open settings to clear bonds", "请在设置中清除配对记录")
                          : BLE_TEXT("Clear unavailable on this SDK", "当前系统无法清除配对");
    }
    if (StopwatchBleRemote::GetRecovery() == StopwatchBleRemote::Recovery::RestartRequired) {
        status = BLE_TEXT("Error - restart device", "出错，请重启设备");
        title = BLE_TEXT("Connection error", "连接出错");
        description = BLE_TEXT("Restart the device", "请重启设备");
    }
    const auto clear = StopwatchBleRemote::GetClearBondsResult();
    const char* recovery = clear == StopwatchBleRemote::ClearBondsResult::Pending
                               ? BLE_TEXT("Preparing...", "准备中...")
                           : clear == StopwatchBleRemote::ClearBondsResult::RestartRequired
                               ? BLE_TEXT("Restart device to clear", "请重启设备以清除")
                           : clear == StopwatchBleRemote::ClearBondsResult::Succeeded
                               ? BLE_TEXT("Store cleared on restart", "重启后已清除记录")
                           : clear == StopwatchBleRemote::ClearBondsResult::Failed
                               ? BLE_TEXT("Clear failed; restart needed", "清除失败，请重启")
                               : BLE_TEXT("BLE may stay connected after leaving", "离开页面后蓝牙可能保持连接");
    if (!StopwatchBleRemote::ClearBondsSupported())
        recovery = BLE_TEXT("Clear unavailable on this SDK", "当前系统无法清除配对");
    const bool clear_available =
        StopwatchBleRemote::ClearBondsSupported() &&
        StopwatchBleRemote::GetRecovery() == StopwatchBleRemote::Recovery::Retry &&
        clear != StopwatchBleRemote::ClearBondsResult::Pending;
    Hidden(buttons_[static_cast<int>(Action::ClearBonds)], !clear_available);
    Text(recovery_status_, recovery);
    Text(status_, status);
    Text(pair_title_, title);
    Text(pair_description_, description);
    if (notice_active_ && lv_tick_elaps(notice_tick_) >= 3000) {
        notice_active_ = false;
        Hidden(notice_, true);
        Hidden(remote_hint_, false);
        Hidden(pair_hint_, false);
        Hidden(settings_hint_, false);
    }
}

bool StopwatchBleRemoteUi::IsVisible() const {
    if (!active_ || root_ == nullptr) {
        return false;
    }
    for (auto* object = root_; object != nullptr; object = lv_obj_get_parent(object)) {
        if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) {
            return false;
        }
    }
    return true;
}

void StopwatchBleRemoteUi::Invoke(Action action) {
    if (!IsVisible()) {
        return;
    }
    switch (action) {
        case Action::ToggleMode:
            NextMode();
            WaitPointers();
            return;
        case Action::Menu:
            if (!confirming_clear_) {
                SetSettings(!settings_);
            }
            return;
        case Action::Back:
            SetSettings(false);
            return;
        case Action::ToggleHaptics:
            if (settings_ && !confirming_clear_) {
                haptics_enabled_ = !haptics_enabled_;
                if (!haptics_enabled_ && cancel_haptic_) {
                    cancel_haptic_();
                }
                Text(haptic_label_, haptics_enabled_ ? BLE_TEXT("Haptics: On", "触觉反馈: 开")
                                                     : BLE_TEXT("Haptics: Off", "触觉反馈: 关"));
            }
            return;
        case Action::ClearBonds:
            if (settings_ && StopwatchBleRemote::ClearBondsSupported() &&
                StopwatchBleRemote::GetRecovery() == StopwatchBleRemote::Recovery::Retry &&
                StopwatchBleRemote::GetClearBondsResult() !=
                    StopwatchBleRemote::ClearBondsResult::Pending) {
                confirming_clear_ = true;
                RenderViews();
                WaitPointers();
            }
            return;
        case Action::CancelClear:
            confirming_clear_ = false;
            RenderViews();
            WaitPointers();
            return;
        case Action::ConfirmClear:
            if (settings_ && confirming_clear_) {
                confirming_clear_ = false;
                Notice(StopwatchBleRemote::ClearBonds()
                           ? BLE_TEXT("Preparing reset", "正在准备清除")
                           : BLE_TEXT("Busy. Try again.", "忙，请重试"));
                Update();
                WaitPointers();
            }
            return;
        case Action::Pair:
        case Action::ManageConnection:
            if (connection_action_ != CurrentConnectionAction()) {
                Update();
                return;
            }
            switch (connection_action_) {
                case ConnectionAction::Disconnect:
                    Notice(StopwatchBleRemote::Disconnect()
                               ? BLE_TEXT("Disconnect requested", "已请求断开")
                               : BLE_TEXT("Busy. Try again.", "忙，请重试"));
                    break;
                case ConnectionAction::Restart:
                    Notice(BLE_TEXT("Restart device first", "请先重启设备"));
                    break;
                case ConnectionAction::Pair:
                    Notice(StopwatchBleRemote::BeginPairing()
                               ? BLE_TEXT("Pairing requested", "已请求配对")
                               : BLE_TEXT("Busy. Try again.", "忙，请重试"));
                    break;
                case ConnectionAction::Retry:
                    backend_active_ = StopwatchBleRemote::Activate();
                    Notice(
                        backend_active_
                            ? BLE_TEXT("Start requested. Then tap Pair.", "已请求启动，请再点配对")
                            : BLE_TEXT("Start failed. Try again.", "启动失败，请重试"));
                    break;
            }
            return;
        default:
            break;
    }
    if (settings_) {
        return;
    }
    if (StopwatchBleRemote::GetState() != StopwatchBleRemote::State::Connected) {
        Notice(BLE_TEXT("Connect a host first", "请先连接主机"));
        return;
    }
    bool accepted = false;
    switch (action) {
        case Action::PptPrevious:
            accepted = mode_ == Mode::Ppt && StopwatchBleRemote::SendPptPrevious();
            break;
        case Action::PptNext:
            accepted = mode_ == Mode::Ppt && StopwatchBleRemote::SendPptNext();
            break;
        case Action::MediaPrevious:
            accepted = mode_ == Mode::Media && StopwatchBleRemote::SendMediaPrevious();
            break;
        case Action::MediaNext:
            accepted = mode_ == Mode::Media && StopwatchBleRemote::SendMediaNext();
            break;
        case Action::PlayPause:
            accepted = mode_ == Mode::Media && StopwatchBleRemote::SendMediaPlayPause();
            break;
        case Action::VolumeDown:
            accepted = mode_ == Mode::Media && StopwatchBleRemote::SendVolumeDown();
            break;
        case Action::VolumeUp:
            accepted = mode_ == Mode::Media && StopwatchBleRemote::SendVolumeUp();
            break;
        case Action::SwipeUp:
            accepted = mode_ == Mode::Swipe && StopwatchBleRemote::SendSwipeUp();
            break;
        case Action::SwipePause:
            accepted = mode_ == Mode::Swipe && StopwatchBleRemote::SendSwipePause();
            break;
        case Action::SwipeDown:
            accepted = mode_ == Mode::Swipe && StopwatchBleRemote::SendSwipeDown();
            break;
        default:
            return;
    }
    if (!accepted) {
        Notice(BLE_TEXT("Not sent. Try again.", "发送失败，请重试"));
    } else if (haptics_enabled_ && haptic_) {
        haptic_();
    }
}

void StopwatchBleRemoteUi::HandleButton(int button) {
    if (!IsVisible() || settings_) {
        return;
    }
    if (button == 0 || button == 1) {
        if (mode_ == Mode::Swipe) {
            Invoke(button == 0 ? Action::SwipeUp : Action::SwipeDown);
        } else if (mode_ == Mode::Media) {
            Invoke(button == 0 ? Action::MediaPrevious : Action::MediaNext);
        } else {
            Invoke(button == 0 ? Action::PptPrevious : Action::PptNext);
        }
    } else if (button == 2) {
        if (StopwatchBleRemote::GetState() != StopwatchBleRemote::State::Connected) {
            Notice(BLE_TEXT("Connect a host first", "请先连接主机"));
            return;
        }
        NextMode();
        WaitPointers();
    }
}

void StopwatchBleRemoteUi::Clicked(lv_event_t* event) {
    auto* self = static_cast<StopwatchBleRemoteUi*>(lv_event_get_user_data(event));
    auto* target = static_cast<lv_obj_t*>(lv_event_get_target(event));
    if (!self->IsVisible()) {
        return;
    }
    for (auto* object = target; object != nullptr; object = lv_obj_get_parent(object)) {
        if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) {
            return;
        }
    }
    for (int i = 0; i < static_cast<int>(Action::Count); ++i) {
        if (target == self->buttons_[i]) {
            self->Invoke(static_cast<Action>(i));
            return;
        }
    }
}

void StopwatchBleRemoteUi::Tick(lv_timer_t* timer) {
    auto* self = static_cast<StopwatchBleRemoteUi*>(lv_timer_get_user_data(timer));
    if (self->IsVisible()) {
        self->Update();
    }
}

void StopwatchBleRemoteUi::WaitPointers() {
    for (auto* input = lv_indev_get_next(nullptr); input != nullptr;
         input = lv_indev_get_next(input)) {
        if (lv_indev_get_type(input) == LV_INDEV_TYPE_POINTER) {
            lv_indev_wait_release(input);
        }
    }
}

#endif
