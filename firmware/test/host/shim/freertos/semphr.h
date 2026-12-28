#pragma once
#include "FreeRTOS.h"
struct SemShim { std::mutex m; std::condition_variable c; bool available; };
typedef SemShim *SemaphoreHandle_t;
inline SemaphoreHandle_t xSemaphoreCreateMutex() { auto *s = new SemShim; s->available = true; return s; }
inline SemaphoreHandle_t xSemaphoreCreateBinary() { auto *s = new SemShim; s->available = false; return s; }
inline int xSemaphoreTake(SemaphoreHandle_t s, uint32_t ms) {
    std::unique_lock<std::mutex> l(s->m);
    auto ready = [s] { return s->available; };
    if (ms == portMAX_DELAY) s->c.wait(l, ready);
    else if (!s->c.wait_for(l, std::chrono::milliseconds(ms), ready)) return pdFALSE;
    s->available = false;
    return pdTRUE;
}
inline int xSemaphoreGive(SemaphoreHandle_t s) { { std::lock_guard<std::mutex> l(s->m); s->available = true; } s->c.notify_one(); return pdTRUE; }
