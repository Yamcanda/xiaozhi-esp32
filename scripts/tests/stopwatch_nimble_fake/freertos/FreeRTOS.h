#pragma once
#include <cstdint>
#include <mutex>
using BaseType_t = int;
using UBaseType_t = unsigned;
// IDF 6.1 embedded Xtensa/RISC-V ports use byte-sized StackType_t.
// This fake does not validate RAM capabilities or real stack alignment.
using StackType_t = uint8_t;
struct StaticTask_t {
    int unused;
};
using portMUX_TYPE = std::mutex;
#define portMUX_INITIALIZER_UNLOCKED \
    {                                \
    }
#define portENTER_CRITICAL(mux) (mux)->lock()
#define portEXIT_CRITICAL(mux) (mux)->unlock()
#define pdTRUE 1
#define portMAX_DELAY UINT32_MAX
