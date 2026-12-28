#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(x) (x)
#define portMAX_DELAY 0xFFFFFFFFU
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
