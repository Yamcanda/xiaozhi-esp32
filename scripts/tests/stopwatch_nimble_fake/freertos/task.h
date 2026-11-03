#pragma once
#include "freertos/FreeRTOS.h"
struct FakeTask;
using TaskHandle_t = FakeTask*;
using TaskFunction_t = void (*)(void*);
TaskHandle_t xTaskCreateStatic(TaskFunction_t, const char*, uint32_t, void*, UBaseType_t,
                               StackType_t*, StaticTask_t*);
BaseType_t xTaskNotifyGive(TaskHandle_t);
uint32_t ulTaskNotifyTake(BaseType_t, uint32_t);
