#pragma once

#include <Arduino.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "fan_policy.h"

extern FanMode fan_requested_mode;
extern bool fan_manual_state;
extern const char *fan_last_reason;
extern uint32_t fan_decision_sample_seq;
extern uint32_t fan_decided_uptime_ms;
extern FanConfig fan_config;
extern FanConfig fan_decision_config;
extern SemaphoreHandle_t xMutexFanControl;

// Put the active-HIGH relay in its safe state before storage or networking starts.
bool fan_commanded_on();

// Yêu cầu điều khiển dùng chung cho web nội bộ và CoreIOT. Hàm chỉ đổi yêu cầu;
// task_fan mới là nơi duy nhất tác động lên relay.
bool fan_request_mode(FanMode mode);
bool fan_request_state(bool on);
// Server (RuleChain) yêu cầu thông gió. Bị từ chối nếu người dùng đang ở chế độ MANUAL.
// Khi tắt, quạt trở về chế độ trước đó.
bool fan_request_cloud_vent(bool on);
bool fan_cloud_vent_active();
void fan_init();
void task_fan(void *pvParameters);
