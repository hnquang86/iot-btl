#pragma once

struct SharedContext;

// Nhiệm vụ MQTT duy nhất giao tiếp với CoreIOT: telemetry, attribute, RPC và OTA.
void task_coreiot(void *pvParameters);
bool CoreIot_connected();
// Báo cho nhiệm vụ MQTT đọc lại máy chủ/token vừa lưu trên web.
void CoreIot_reload();
