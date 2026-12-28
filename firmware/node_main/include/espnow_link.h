#pragma once

#include <Arduino.h>

struct SharedContext;

struct RemoteSnapshot {
    bool seen = false;
    bool online = false;   // có gói trong REMOTE_TIMEOUT_MS gần nhất
    bool valid = false;    // cảm biến ở node xa đọc được
    float temperature = 0.0f;
    float humidity = 0.0f;
    uint32_t nodeId = 0;
    uint32_t seq = 0;
    uint32_t ageMs = 0;
    int rssi = 0;
    uint32_t received = 0;
    uint32_t lost = 0;
    uint32_t duplicates = 0;
    float lossPercent = 0.0f;
    uint32_t txTotal = 0;
    uint32_t ackTotal = 0;
    uint32_t rttUs = 0;
};

static constexpr uint32_t REMOTE_TIMEOUT_MS = 20000U;

void EspNow_begin(SharedContext *ctx);
// Gọi lại mỗi khi Wi-Fi đổi chế độ, vì tắt Wi-Fi cũng làm mất trạng thái ESP-NOW.
void EspNow_restart();
RemoteSnapshot EspNow_snapshot();
