#pragma once

// Non-shipping composition of the existing backend fake with task/NPL fakes.
// Rename only the scheduler functions; all BLE behavior remains the backend fake.
#define xTaskCreateStatic backend_stub_xTaskCreateStatic
#define xTaskCreate backend_stub_xTaskCreate
#define xTaskNotifyGive backend_stub_xTaskNotifyGive
#define ulTaskNotifyTake backend_stub_ulTaskNotifyTake
#define nimble_port_run backend_stub_nimble_port_run
#define nimble_port_deinit backend_stub_nimble_port_deinit
#include "stopwatch_ble_backend_stubs.h"
#undef xTaskCreateStatic
#undef xTaskCreate
#undef xTaskNotifyGive
#undef ulTaskNotifyTake
#undef nimble_port_run
#undef nimble_port_deinit

using BaseType_t = int;
using UBaseType_t = unsigned;
constexpr uint32_t portMAX_DELAY = UINT32_MAX;

TaskHandle_t xTaskCreateStatic(void (*)(void*), const char*, unsigned, void*, int, StackType_t*,
                               StaticTask_t*);
int xTaskCreate(void (*)(void*), const char*, unsigned, void*, int, TaskHandle_t*);
void xTaskNotifyGive(TaskHandle_t);
uint32_t ulTaskNotifyTake(int, int);
void nimble_port_run();
void nimble_port_deinit();

struct ble_npl_event {
    void (*callback)(ble_npl_event*) = nullptr;
    void* arg = nullptr;
    bool queued = false;
    bool initialized = false;
};
struct ble_npl_eventq {};
void ble_npl_event_init(ble_npl_event*, void (*)(ble_npl_event*), void*);
void* ble_npl_event_get_arg(ble_npl_event*);
void ble_npl_eventq_put(ble_npl_eventq*, ble_npl_event*);
ble_npl_eventq* nimble_port_get_dflt_eventq();
