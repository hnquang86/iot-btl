// Node cảm biến từ xa (T06): đọc DHT20 mỗi 5 giây và gửi về node trung tâm bằng ESP-NOW.
//
// ESP-NOW chỉ hoạt động khi hai mạch ở cùng kênh Wi-Fi. Node trung tâm phải theo kênh của
// router, nên node này tự dò kênh 1..13 khi mất liên lạc rồi lưu lại kênh tìm được.
#include <Adafruit_NeoPixel.h>
#include <Arduino.h>
#include <DHT20.h>
#include <Preferences.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_mac.h>
#include <esp_now.h>
#include <esp_wifi.h>

#include "espnow_protocol.h"

using namespace espnow_proto;

static constexpr uint8_t SDA_PIN = 11, SCL_PIN = 12, NEO_PIN = 45;
static constexpr uint32_t SAMPLE_MS = 5000;
static constexpr uint32_t ACK_TIMEOUT_MS = 80;
static constexpr uint8_t MAX_ATTEMPTS = 3;
static constexpr uint8_t CHANNEL_MIN = 1, CHANNEL_MAX = 13;
static const uint8_t BROADCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

struct AckEvent {
    AckPacket packet;
    uint8_t mac[6];
    uint32_t receivedUs;
};

static DHT20 dht20;
static Adafruit_NeoPixel pixel(1, NEO_PIN, NEO_GRB + NEO_KHZ800);
static Preferences prefs;
static QueueHandle_t ackQueue;
static uint8_t hubMac[6];
static bool hubKnown = false;
static uint8_t channel = 1;
static uint32_t nodeId, bootId, seq = 0, txTotal = 0, ackTotal = 0, lastRttUs = 0;

static void setColor(uint8_t r, uint8_t g, uint8_t b)
{
    pixel.setPixelColor(0, pixel.Color(r, g, b));
    pixel.show();
}

static void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int length)
{
    AckEvent event;
    if (length <= 0 || !parse(data, static_cast<size_t>(length), TYPE_ACK, event.packet)) return;
    if (event.packet.nodeId != nodeId) return;
    memcpy(event.mac, info->src_addr, 6);
    event.receivedUs = micros();
    xQueueSend(ackQueue, &event, 0);
}

static bool ensurePeer(const uint8_t *mac)
{
    if (esp_now_is_peer_exist(mac)) return true;
    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = 0;  // dùng kênh hiện tại
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = false;
    return esp_now_add_peer(&peer) == ESP_OK;
}

static void setChannel(uint8_t value)
{
    channel = value;
    esp_wifi_set_channel(value, WIFI_SECOND_CHAN_NONE);
}

// Phát một lần rồi chờ ACK đúng seq.
static bool transmit(SensorPacket &packet, const uint8_t *mac, uint8_t attempt, bool probing, AckEvent &ack)
{
    if (!ensurePeer(mac)) return false;
    xQueueReset(ackQueue);
    if (!probing) ++txTotal;
    packet.attempt = attempt;
    packet.txTotal = txTotal;
    packet.ackTotal = ackTotal;
    packet.lastRttUs = lastRttUs;
    seal(packet, TYPE_SENSOR);
    const uint32_t startedUs = micros();
    if (esp_now_send(mac, reinterpret_cast<const uint8_t *>(&packet), sizeof(packet)) != ESP_OK) return false;
    const uint32_t startedMs = millis();
    while (millis() - startedMs < ACK_TIMEOUT_MS) {
        if (xQueueReceive(ackQueue, &ack, pdMS_TO_TICKS(10)) != pdTRUE) continue;
        if (ack.packet.seq != packet.seq) continue;
        if (!probing) {
            ++ackTotal;
            lastRttUs = ack.receivedUs - startedUs;
        }
        return true;
    }
    return false;
}

static bool scanForHub(SensorPacket &packet, AckEvent &ack)
{
    Serial.println("[ESPNOW] Mat lien lac, do kenh 1..13");
    const uint8_t previous = channel;
    for (uint8_t c = CHANNEL_MIN; c <= CHANNEL_MAX; ++c) {
        setChannel(c);
        for (uint8_t i = 0; i < 2; ++i) {
            if (transmit(packet, BROADCAST, i + 1, true, ack)) {
                memcpy(hubMac, ack.mac, 6);
                hubKnown = true;
                prefs.putUChar("channel", c);
                Serial.printf("[ESPNOW] Tim thay node trung tam %02X:%02X:%02X:%02X:%02X:%02X, kenh %u\n",
                              hubMac[0], hubMac[1], hubMac[2], hubMac[3], hubMac[4], hubMac[5], c);
                return true;
            }
        }
    }
    setChannel(previous);
    return false;
}

void setup()
{
    Serial.begin(115200);
    pixel.begin();
    pixel.setBrightness(40);
    setColor(0, 0, 255);

    Wire.begin(SDA_PIN, SCL_PIN);
    dht20.begin();

    prefs.begin("espnow", false);
    channel = prefs.getUChar("channel", 1);
    if (channel < CHANNEL_MIN || channel > CHANNEL_MAX) channel = 1;

    ackQueue = xQueueCreate(8, sizeof(AckEvent));
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    setChannel(channel);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    memcpy(&nodeId, mac + 2, 4);
    bootId = esp_random();

    if (ackQueue == nullptr || esp_now_init() != ESP_OK || esp_now_register_recv_cb(onReceive) != ESP_OK) {
        Serial.println("[ESPNOW] Khoi tao that bai, khoi dong lai");
        delay(3000);
        ESP.restart();
    }
    Serial.printf("[BOOT] Node cam bien id=%08lX, kenh=%u\n", static_cast<unsigned long>(nodeId), channel);
}

void loop()
{
    static uint32_t lastSample = 0;
    if (lastSample != 0 && millis() - lastSample < SAMPLE_MS) {
        delay(10);
        return;
    }
    lastSample = millis();

    const int status = dht20.isConnected() ? dht20.read() : DHT20_ERROR_CONNECT;
    SensorPacket packet = {};
    packet.nodeId = nodeId;
    packet.bootId = bootId;
    packet.seq = ++seq;
    packet.uptimeMs = millis();
    set_reading(packet, dht20.getTemperature(), dht20.getHumidity(), status == DHT20_OK);

    AckEvent ack = {};
    bool delivered = false;
    if (hubKnown)
        for (uint8_t i = 1; i <= MAX_ATTEMPTS && !delivered; ++i) delivered = transmit(packet, hubMac, i, false, ack);
    if (!delivered) delivered = scanForHub(packet, ack);

    const bool valid = packet.flags & SENSOR_FLAG_VALID;
    Serial.printf("[NODE] seq=%lu T=%.2f RH=%.2f valid=%d ack=%d tx=%lu acked=%lu rtt=%luus kenh=%u\n",
                  static_cast<unsigned long>(seq), packet.tempCenti / 100.0f, packet.humiCenti / 100.0f, valid,
                  delivered, static_cast<unsigned long>(txTotal), static_cast<unsigned long>(ackTotal),
                  static_cast<unsigned long>(lastRttUs), channel);

    // Tím: mất liên lạc. Vàng: lỗi cảm biến. Đỏ: server yêu cầu thông gió.
    // Xanh dương: quạt đang chạy. Xanh lá: bình thường.
    if (!delivered) setColor(160, 0, 160);
    else if (!valid) setColor(255, 160, 0);
    else if (ack.packet.flags & ACK_FLAG_CLOUD_VENT) setColor(255, 0, 0);
    else if (ack.packet.flags & ACK_FLAG_FAN_ON) setColor(0, 80, 255);
    else setColor(0, 255, 0);
}
