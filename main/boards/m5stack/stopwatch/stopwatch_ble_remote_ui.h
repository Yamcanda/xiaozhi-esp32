#pragma once

#include "sdkconfig.h"

#if CONFIG_STOPWATCH_LOCAL_APPS && CONFIG_STOPWATCH_BLE_REMOTE

#include <lvgl.h>

#include <functional>
#include <utility>

#include "stopwatch_ble_remote.h"

// The shell holds the display lock for all page and button operations.
class StopwatchBleRemoteUi {
public:
    void Setup(lv_obj_t* parent);
    void SetHapticCallback(std::function<void()> callback) { haptic_ = std::move(callback); }
    void SetHapticCancelCallback(std::function<void()> callback) {
        cancel_haptic_ = std::move(callback);
    }
    // Closing gates new controls; an already committed action may still be sent.
    // A BLE connection may remain in the background.
    void Open();
    void Close();
    void HandleButton(int button);
    lv_obj_t* root() const { return root_; }

private:
    enum class Action {
        ToggleMode,
        PptPrevious,
        PptNext,
        MediaPrevious,
        MediaNext,
        PlayPause,
        VolumeDown,
        VolumeUp,
        SwipeUp,
        SwipePause,
        SwipeDown,
        Menu,
        Back,
        Pair,
        ManageConnection,
        ToggleHaptics,
        ClearBonds,
        ConfirmClear,
        CancelClear,
        Count
    };
    enum class Mode { Ppt, Media, Swipe };
    enum class ConnectionAction { Disconnect, Restart, Pair, Retry };
    ConnectionAction connection_action_ = ConnectionAction::Retry;
    ConnectionAction CurrentConnectionAction() const;

    std::function<void()> haptic_;
    std::function<void()> cancel_haptic_;
    // Retained while this UI exists, including page close/reopen; not persisted.
    bool haptics_enabled_ = false;
    bool active_ = false;
    bool backend_active_ = false;
    Mode mode_ = Mode::Ppt;
    bool settings_ = false;
    bool confirming_clear_ = false;
    StopwatchBleRemote::State state_ = StopwatchBleRemote::State::Stopped;
    uint32_t notice_tick_ = 0;
    bool notice_active_ = false;
    lv_obj_t* root_ = nullptr;
    lv_obj_t* remote_ = nullptr;
    lv_obj_t* ppt_ = nullptr;
    lv_obj_t* media_controls_ = nullptr;
    lv_obj_t* swipe_controls_ = nullptr;
    lv_obj_t* pair_view_ = nullptr;
    lv_obj_t* settings_view_ = nullptr;
    lv_obj_t* confirm_view_ = nullptr;
    lv_obj_t* recovery_status_ = nullptr;
    lv_obj_t* status_ = nullptr;
    lv_obj_t* status_dot_ = nullptr;
    lv_obj_t* notice_ = nullptr;
    lv_obj_t* remote_hint_ = nullptr;
    lv_obj_t* pair_hint_ = nullptr;
    lv_obj_t* settings_hint_ = nullptr;
    lv_obj_t* pair_title_ = nullptr;
    lv_obj_t* pair_description_ = nullptr;
    lv_obj_t* pair_label_ = nullptr;
    lv_obj_t* manage_label_ = nullptr;
    lv_obj_t* haptic_label_ = nullptr;
    lv_obj_t* mode_indicator_ = nullptr;
    lv_obj_t* mode_ppt_label_ = nullptr;
    lv_obj_t* mode_media_label_ = nullptr;
    lv_obj_t* mode_swipe_label_ = nullptr;
    lv_obj_t* buttons_[static_cast<int>(Action::Count)] = {};
    lv_timer_t* timer_ = nullptr;

    lv_obj_t* Button(lv_obj_t* parent, Action action, const char* text, int x, int y, int width,
                     int height, bool primary = false);
    void Update();
    void RenderViews();
    void SetMode(Mode mode);
    void NextMode();
    void SetSettings(bool settings);
    void Notice(const char* text);
    void Invoke(Action action);
    bool IsVisible() const;
    static void Clicked(lv_event_t* event);
    static void Tick(lv_timer_t* timer);
    static void WaitPointers();
};

#endif
