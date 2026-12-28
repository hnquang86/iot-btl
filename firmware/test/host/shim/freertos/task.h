#pragma once
#include "FreeRTOS.h"
#include <thread>
typedef void *TaskHandle_t;
inline uint32_t ulTaskNotifyTake(int, uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); return 0; }
inline void xTaskNotifyGive(TaskHandle_t) {}
