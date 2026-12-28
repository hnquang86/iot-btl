// Phía nhận ESP-NOW trên node trung tâm (T06).
#include "espnow_link.h"

#include <WiFi.h>
#include <esp_now.h>

#include "coreiot_client.h"
#include "espnow_protocol.h"
#include "fan.h"
#include "serial_log.h"
#include "shared_context.h"

using namespace espnow_proto;

struct RxEvent {
    SensorPacket packet;
    uint8_t mac[6];
    int8_t rssi;
};

static SharedContext *s_ctx = nullptr;
static QueueHandle_t s_queue = nullptr;
static SemaphoreHandle_t s_stateMutex = nullptr;
static SemaphoreHandle_t s_radioMutex = nullptr;
static LinkStats s_stats;
static SensorPacket s_last = {};
static uint32_t s_lastMs = 0;
static int s_rssi = 0;
static bool s_seen = false;

static void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int length)
{
    RxEvent event;
    if (length <= 0 || !parse(data, static_cast<size_t>(length), TYPE_SENSOR, event.packet)) return;
    memcpy(event.mac, info->src_addr, 6);
    event.rssi = info->rx_ctrl ? info->rx_ctrl->rssi : 0;
    xQueueSend(s_queue, &event, 0);
}

static void sendAck(const RxEvent &event)
{
    int risk = 1;
    if (xSemaphoreTake(s_ctx->mutexContext, pdMS_TO_TICKS(20)) == pdTRUE) {
        risk = s_ctx->lcdState;
        xSemaphoreGive(s_ctx->mutexContext);
    }
    AckPacket ack = {};
    ack.nodeId = event.packet.nodeId;
    ack.seq = event.packet.seq;
    ack.risk = static_cast<uint8_t>(risk);
    if (fan_commanded_on()) ack.flags |= ACK_FLAG_FAN_ON;
    if (CoreIot_connected()) ack.flags |= ACK_FLAG_CLOUD;
    if (fan_cloud_vent_active()) ack.flags |= ACK_FLAG_CLOUD_VENT;
    seal(ack, TYPE_ACK);

    if (xSemaphoreTake(s_radioMutex, pdMS_TO_TICKS(50)) != pdTRUE) return;
    const wifi_interface_t interface = WiFi.getMode() == WIFI_AP ? WIFI_IF_AP : WIFI_IF_STA;
    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, event.mac, 6);
    peer.channel = 0;
    peer.ifidx = interface;
    peer.encrypt = false;
    esp_err_t result = esp_now_is_peer_exist(event.mac) ? esp_now_mod_peer(&peer) : esp_now_add_peer(&peer);
    if (result == ESP_OK) esp_now_send(event.mac, reinterpret_cast<const uint8_t *>(&ack), sizeof(ack));
    xSemaphoreGive(s_radioMutex);
}

static void task_espnow(void *)
{
    RxEvent event;
    while (true) {
        if (xQueueReceive(s_queue, &event, portMAX_DELAY) != pdTRUE) continue;
        sendAck(event);  // trả lời ngay cả với gói lặp, vì ACK trước có thể đã mất
        xSemaphoreTake(s_stateMutex, portMAX_DELAY);
        const bool fresh = s_stats.accept(event.packet.bootId, event.packet.seq);
        s_last = event.packet;
        s_lastMs = millis();
        s_rssi = event.rssi;
        s_seen = true;
        const float loss = s_stats.lossPercent();
        xSemaphoreGive(s_stateMutex);
        if (!fresh) continue;
        serialLogLock();
        Serial.printf("[ESPNOW] node=%08lX seq=%lu T=%.2f RH=%.2f rssi=%d attempt=%u loss=%.2f%% rtt=%luus\n",
                      static_cast<unsigned long>(event.packet.nodeId), static_cast<unsigned long>(event.packet.seq),
                      event.packet.tempCenti / 100.0f, event.packet.humiCenti / 100.0f, event.rssi,
                      event.packet.attempt, loss, static_cast<unsigned long>(event.packet.lastRttUs));
        serialLogUnlock();
    }
}

void EspNow_begin(SharedContext *ctx)
{
    s_ctx = ctx;
    s_queue = xQueueCreate(8, sizeof(RxEvent));
    s_stateMutex = xSemaphoreCreateMutex();
    s_radioMutex = xSemaphoreCreateMutex();
    if (!s_queue || !s_stateMutex || !s_radioMutex ||
        xTaskCreate(task_espnow, "Task ESP-NOW", 4096, nullptr, 3, nullptr) != pdPASS) {
        Serial.println("[ESPNOW] Khong du bo nho, tat node tu xa");
        s_queue = nullptr;
        return;
    }
    if (WiFi.getMode() != WIFI_OFF) EspNow_restart();
}

void EspNow_restart()
{
    if (s_queue == nullptr) return;
    xSemaphoreTake(s_radioMutex, portMAX_DELAY);
    WiFi.setSleep(false);  // modem-sleep làm rơi gói ESP-NOW
    esp_now_deinit();
    const bool ok = esp_now_init() == ESP_OK && esp_now_register_recv_cb(onReceive) == ESP_OK;
    xSemaphoreGive(s_radioMutex);
    Serial.printf("[ESPNOW] %s, kenh %d\n", ok ? "san sang" : "khoi tao that bai", static_cast<int>(WiFi.channel()));
}

RemoteSnapshot EspNow_snapshot()
{
    RemoteSnapshot out;
    if (s_stateMutex == nullptr || xSemaphoreTake(s_stateMutex, pdMS_TO_TICKS(100)) != pdTRUE) return out;
    out.seen = s_seen;
    if (s_seen) {
        out.ageMs = millis() - s_lastMs;
        out.online = out.ageMs <= REMOTE_TIMEOUT_MS;
        out.valid = out.online && (s_last.flags & SENSOR_FLAG_VALID);
        out.temperature = s_last.tempCenti / 100.0f;
        out.humidity = s_last.humiCenti / 100.0f;
        out.nodeId = s_last.nodeId;
        out.seq = s_last.seq;
        out.rssi = s_rssi;
        out.received = s_stats.received();
        out.lost = s_stats.lost();
        out.duplicates = s_stats.duplicates();
        out.lossPercent = s_stats.lossPercent();
        out.txTotal = s_last.txTotal;
        out.ackTotal = s_last.ackTotal;
        out.rttUs = s_last.lastRttUs;
    }
    xSemaphoreGive(s_stateMutex);
    return out;
}
