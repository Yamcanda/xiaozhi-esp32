#pragma once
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
