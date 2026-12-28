// Kết nối CoreIOT qua MQTT (T11, T12, T14).
// Mọi thao tác MQTT chỉ chạy trong task_coreiot vì PubSubClient không an toàn đa luồng.
#include "coreiot_client.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <Update.h>
#include <WiFi.h>
#include <mbedtls/sha256.h>
#include <sys/time.h>

#include <atomic>
#include <deque>
#include <string>

#include "coreiot_protocol.h"
#include "device_config.h"
#include "espnow_link.h"
#include "fan.h"
#include "fan_config.h"
#include "serial_log.h"
#include "shared_context.h"
#include "secrets.h"
#include "version.h"

using namespace coreiot;

static constexpr size_t BACKLOG_MAX = 40;            // khoảng 3 phút dữ liệu khi mất mạng
static constexpr uint32_t ML_WAIT_MS = 500;          // chờ kết quả TinyML của cùng mẫu
static constexpr time_t VALID_EPOCH = 1577836800;    // 2020-01-01
static constexpr char SHARED_KEYS[] =
    "{\"sharedKeys\":\"fan_temp_on,fan_temp_off,fan_humi_on,fan_humi_off,fan_logic,fan_mode,"
    "fw_title,fw_version,fw_size,fw_checksum,fw_checksum_algorithm\"}";

static WiFiClient s_net;
static PubSubClient s_mqtt(s_net);
static SharedContext *s_ctx = nullptr;
static std::atomic<bool> s_connected{false};
static std::atomic<bool> s_reload{false};
static std::deque<std::string> s_backlog;
static char s_host[129] = {};
static char s_token[129] = {};

static FwDownload s_download;
static mbedtls_sha256_context s_sha;
static std::string s_fwVersion, s_fwChecksum, s_fwRejected;
static uint32_t s_fwRequestId = 0, s_fwStartedMs = 0;
static int s_fwReportedPercent = -1;
static std::string s_appliedMode;

bool CoreIot_connected() { return s_connected.load(); }
void CoreIot_reload() { s_reload.store(true); }

static void logLine(const char *format, ...)
{
    char line[200];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    serialLogLock();
    Serial.println(line);
    serialLogUnlock();
}

static bool publishJson(const char *topic, const JsonDocument &doc)
{
    std::string payload;
    serializeJson(doc, payload);
    return s_mqtt.publish(topic, reinterpret_cast<const uint8_t *>(payload.data()), payload.size(), false);
}

// ---------------------------------------------------------------- OTA (T14)

static void reportFirmware(const char *state, const char *error = nullptr)
{
    JsonDocument doc;
    doc["current_fw_title"] = FW_TITLE;
    doc["current_fw_version"] = FW_VERSION;
    doc["fw_state"] = state;
    if (error) doc["fw_error"] = error;
    publishJson(TOPIC_TELEMETRY, doc);
    logLine("[OTA] %s%s%s", state, error ? ": " : "", error ? error : "");
}

static void failFirmware(const char *error)
{
    s_download.stop();
    Update.abort();
    s_fwRejected = s_fwVersion;  // không lặp vô hạn với cùng một gói lỗi
    reportFirmware("FAILED", error);
}

static std::string installedChecksum()
{
    Preferences prefs;
    char text[65] = {};
    if (prefs.begin("ota", true)) {
        prefs.getString("sha256", text, sizeof(text));
        prefs.end();
    }
    return text;
}

static void rememberChecksum(const std::string &checksum)
{
    Preferences prefs;
    if (prefs.begin("ota", false)) {
        prefs.putString("sha256", checksum.c_str());
        prefs.end();
    }
}

static void considerFirmware(JsonVariantConst attributes)
{
    const char *title = attributes["fw_title"];
    const char *version = attributes["fw_version"];
    if (!title || !version || s_download.active()) return;
    if (strcmp(version, FW_VERSION) == 0) {
        // Cập nhật thành công: xóa dấu để sau này có thể cài lại chính gói này.
        if (strcmp(title, FW_TITLE) == 0 && !installedChecksum().empty()) rememberChecksum("");
        return;
    }
    if (s_fwRejected == version) return;
    s_fwVersion = version;
    if (strcmp(title, FW_TITLE) != 0) return failFirmware("fw_title khong khop thiet bi");
    const uint32_t size = attributes["fw_size"] | 0U;
    const char *algorithm = attributes["fw_checksum_algorithm"] | "";
    s_fwChecksum = attributes["fw_checksum"] | "";
    if (strcasecmp(algorithm, "SHA256") != 0 || !is_sha256_hex(s_fwChecksum))
        return failFirmware("can checksum SHA256");
    // Gói đã cài nhưng FW_VERSION trong mã khác phiên bản khai báo khi upload:
    // nếu không chặn, thiết bị sẽ cập nhật và khởi động lại vô hạn.
    if (installedChecksum() == s_fwChecksum) return failFirmware("FW_VERSION trong goi khac phien ban khai bao");
    if (!Update.begin(size)) return failFirmware("khong du dung luong phan vung OTA");
    if (!s_download.begin(++s_fwRequestId, size)) return failFirmware("fw_size khong hop le");
    mbedtls_sha256_init(&s_sha);
    mbedtls_sha256_starts(&s_sha, 0);
    s_fwStartedMs = millis();
    s_fwReportedPercent = 0;
    logLine("[OTA] %s -> %s, %u byte", FW_VERSION, version, static_cast<unsigned>(size));
    reportFirmware("DOWNLOADING");
}

static void finishFirmware()
{
    uint8_t digest[32];
    mbedtls_sha256_finish(&s_sha, digest);
    char hex[65];
    for (int i = 0; i < 32; ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    reportFirmware("DOWNLOADED");
    if (strcasecmp(hex, s_fwChecksum.c_str()) != 0) return failFirmware("sai checksum SHA256");
    reportFirmware("VERIFIED");
    if (!Update.end(true)) return failFirmware("khong ghi duoc phan vung OTA");
    rememberChecksum(s_fwChecksum);

    JsonDocument doc;
    doc["ota_download_ms"] = millis() - s_fwStartedMs;
    doc["ota_retries"] = s_download.retries();
    publishJson(TOPIC_TELEMETRY, doc);
    reportFirmware("UPDATING");
    for (int i = 0; i < 20; ++i) { s_mqtt.loop(); delay(50); }
    s_mqtt.disconnect();
    delay(200);
    ESP.restart();
}

static void onFirmwareChunk(uint32_t requestId, uint32_t index, uint8_t *data, size_t length)
{
    const auto result = s_download.onChunk(requestId, index, length);
    if (result == FwDownload::Result::Ignored) return;
    if (result == FwDownload::Result::Error) return failFirmware("chunk sai kich thuoc");
    mbedtls_sha256_update(&s_sha, data, length);
    if (Update.write(data, length) != length) return failFirmware("loi ghi flash");
    if (result == FwDownload::Result::Complete) return finishFirmware();
    const int percent = s_download.percent();
    if (percent >= s_fwReportedPercent + 10) {
        s_fwReportedPercent = percent - percent % 10;
        JsonDocument doc;
        doc["fw_progress"] = percent;
        publishJson(TOPIC_TELEMETRY, doc);
        logLine("[OTA] %d%%", percent);
    }
}

static void pollFirmware()
{
    bool failed = false;
    if (s_download.poll(millis(), failed)) {
        char topic[64], size[12];
        snprintf(topic, sizeof(topic), "v2/fw/request/%u/chunk/%u", static_cast<unsigned>(s_download.requestId()),
                 static_cast<unsigned>(s_download.nextChunk()));
        snprintf(size, sizeof(size), "%u", static_cast<unsigned>(FW_CHUNK_SIZE));
        s_mqtt.publish(topic, size);
    }
    if (failed) failFirmware("qua han khi tai firmware");
}

// ---------------------------------------------------- Attribute và RPC (T11, T12)

static bool parseMode(const char *text, FanMode &mode)
{
    if (!text) return false;
    if (strcasecmp(text, "AUTO") == 0) mode = FanMode::Auto;
    else if (strcasecmp(text, "SHADOW") == 0) mode = FanMode::Shadow;
    else if (strcasecmp(text, "AI") == 0) mode = FanMode::Ai;
    else if (strcasecmp(text, "MANUAL") == 0) mode = FanMode::Manual;
    else return false;
    return true;
}

static void applyAttributes(JsonVariantConst attributes)
{
    const char *keys[] = {"fan_temp_on", "fan_temp_off", "fan_humi_on", "fan_humi_off", "fan_logic"};
    bool touched = false;
    for (const char *key : keys) touched = touched || !attributes[key].isNull();
    if (touched) {
        FanConfig current;
        if (xSemaphoreTake(xMutexFanControl, pdMS_TO_TICKS(500)) == pdTRUE) {
            current = fan_config;
            xSemaphoreGive(xMutexFanControl);
        }
        FanConfig config = current;
        if (!config.configured) {
            config.temperatureOn = fan_model::REF_T_ON;
            config.temperatureOff = fan_model::REF_T_OFF;
            config.humidityOn = fan_model::REF_H_ON;
            config.humidityOff = fan_model::REF_H_OFF;
            config.configured = true;
        }
        config.temperatureOn = attributes["fan_temp_on"] | config.temperatureOn;
        config.temperatureOff = attributes["fan_temp_off"] | config.temperatureOff;
        config.humidityOn = attributes["fan_humi_on"] | config.humidityOn;
        config.humidityOff = attributes["fan_humi_off"] | config.humidityOff;
        const char *logic = attributes["fan_logic"];
        if (logic) config.requireBoth = strcasecmp(logic, "all") == 0;
        if (!fan_config_is_valid(config)) logLine("[COREIOT] Nguong quat khong hop le, giu cau hinh cu");
        else if (!fan_configs_equal(config, current)) {
            const bool saved = fan_save_config(config);
            logLine("[COREIOT] %s nguong quat T %.1f/%.1f RH %.1f/%.1f", saved ? "Da luu" : "Khong luu duoc",
                    config.temperatureOn, config.temperatureOff, config.humidityOn, config.humidityOff);
        }
    }
    const char *modeText = attributes["fan_mode"];
    FanMode mode;
    if (modeText && s_appliedMode != modeText && parseMode(modeText, mode) && fan_request_mode(mode)) {
        s_appliedMode = modeText;
        logLine("[COREIOT] Che do quat: %s", modeText);
    }
    considerFirmware(attributes);
}

static void onRpc(const char *requestId, JsonVariantConst request)
{
    const std::string id(requestId);  // bộ đệm topic bị ghi đè khi publish
    const std::string method(request["method"] | "");
    JsonVariantConst params = request["params"];
    JsonDocument reply;

    if (method == "ping") {
        reply["ok"] = true;
        reply["uptime_ms"] = millis();
    } else if (method == "getFan") {
        reply.set(fan_commanded_on());
    } else if (method == "setFan") {
        const bool on = params.is<bool>() ? params.as<bool>() : params["on"].as<bool>();
        const bool ok = fan_request_state(on);
        reply["ok"] = ok;
        reply["fan_on"] = on;
    } else if (method == "getFanMode") {
        FanMode mode = FanMode::Auto;
        if (xSemaphoreTake(xMutexFanControl, pdMS_TO_TICKS(200)) == pdTRUE) {
            mode = fan_requested_mode;
            xSemaphoreGive(xMutexFanControl);
        }
        reply.set(fan_mode_name(mode));
    } else if (method == "setFanMode") {
        FanMode mode;
        const char *text = params.is<const char *>() ? params.as<const char *>() : params["mode"].as<const char *>();
        const bool ok = parseMode(text, mode) && fan_request_mode(mode);
        reply["ok"] = ok;
        if (!ok) reply["error"] = "che do khong hop le hoac chua cau hinh nguong";
    } else if (method == "setCloudVent") {
        const bool on = params.is<bool>() ? params.as<bool>() : params["on"].as<bool>();
        const bool ok = fan_request_cloud_vent(on);
        reply["ok"] = ok;
        if (!ok) reply["error"] = "nguoi dung dang dieu khien bang tay";
    } else {
        reply["ok"] = false;
        reply["error"] = "method khong ho tro";
    }
    logLine("[RPC] %s", method.c_str());
    publishJson((std::string(TOPIC_RPC_RESPONSE_PREFIX) + id).c_str(), reply);
}

static void onMessage(char *topic, uint8_t *payload, unsigned int length)
{
    uint32_t requestId, chunk;
    if (parse_fw_topic(topic, requestId, chunk)) return onFirmwareChunk(requestId, chunk, payload, length);

    JsonDocument doc;
    if (deserializeJson(doc, payload, length) != DeserializationError::Ok) return;
    if (starts_with(topic, TOPIC_RPC_REQUEST_PREFIX))
        onRpc(topic + strlen(TOPIC_RPC_REQUEST_PREFIX), doc.as<JsonVariantConst>());
    else if (starts_with(topic, TOPIC_ATTR_RESPONSE_PREFIX))
        applyAttributes(doc["shared"].as<JsonVariantConst>());
    else if (strcmp(topic, TOPIC_ATTRIBUTES) == 0)
        applyAttributes(doc.as<JsonVariantConst>());
}

// ---------------------------------------------------------------- Telemetry

static bool buildTelemetry(JsonDocument &doc, int64_t &timestampMs)
{
    if (xSemaphoreTake(s_ctx->mutexContext, pdMS_TO_TICKS(500)) != pdTRUE) return false;
    const float temperature = s_ctx->temperature, humidity = s_ctx->humidity;
    const uint32_t sampledAt = s_ctx->dhtSampledAtMs, seq = s_ctx->sampleSeq, now = millis();
    const bool dhtValid = dht_sample_is_fresh(s_ctx->dhtSampleValid, sampledAt, now)
        && dht_sample_values_are_valid(temperature, humidity);
    const bool soilValid = soil_sample_is_fresh(s_ctx->soilSampleValid, s_ctx->soilSampledAtMs, now);
    const int soil = s_ctx->soilMoisture, risk = s_ctx->lcdState;
    const bool fanAtSample = s_ctx->fanOnAtSample;
    const MlResult ml = s_ctx->ml;
    const AiStatus status = ml_effective_status(ml, seq, s_ctx->dhtSampleValid, sampledAt, now);
    char bootId[33];
    memcpy(bootId, s_ctx->bootId, sizeof(bootId));
    timestampMs = s_ctx->timestampReal >= VALID_EPOCH
        ? static_cast<int64_t>(s_ctx->timestampReal) * 1000 + s_ctx->timestampRealUs / 1000 : 0;
    xSemaphoreGive(s_ctx->mutexContext);
    if (seq == 0) return false;

    if (dhtValid) {
        doc["temperature"] = roundf(temperature * 100.0f) / 100.0f;
        doc["humidity"] = roundf(humidity * 100.0f) / 100.0f;
        doc["risk_level"] = risk;
    }
    doc["sensor_ok"] = dhtValid;
    if (soilValid) doc["soil_moisture"] = soil;
    doc["ai_status"] = ai_status_name(status);
    if (status == AiStatus::Ready && ml_probabilities_valid(ml)) {
        doc["ai_class"] = fan_action_name(ml.predicted);
        doc["ai_score"] = ml.probabilities[static_cast<int>(ml.predicted)];
        doc["ai_inference_ms"] = ml.inferenceMs;
    }
    // Các trường dưới đây giúp ghép lại phiên đo khi huấn luyện mô hình (T05).
    doc["boot_id"] = bootId;
    doc["sample_seq"] = seq;
    doc["sampled_uptime_ms"] = sampledAt;
    doc["fan_on_at_sample"] = fanAtSample;

    doc["fan_on"] = fan_commanded_on();
    doc["cloud_vent"] = fan_cloud_vent_active();
    if (xSemaphoreTake(xMutexFanControl, pdMS_TO_TICKS(200)) == pdTRUE) {
        doc["fan_mode"] = fan_mode_name(fan_requested_mode);
        doc["fan_reason"] = fan_last_reason;
        xSemaphoreGive(xMutexFanControl);
    }

    const RemoteSnapshot remote = EspNow_snapshot();
    doc["remote_online"] = remote.online;
    if (remote.valid) {
        doc["remote_temperature"] = remote.temperature;
        doc["remote_humidity"] = remote.humidity;
    }
    if (remote.online) {
        doc["remote_rssi"] = remote.rssi;
        doc["remote_loss_pct"] = remote.lossPercent;
        doc["remote_rtt_ms"] = remote.rttUs / 1000.0f;
        doc["remote_received"] = remote.received;
        doc["remote_lost"] = remote.lost;
        doc["remote_tx_total"] = remote.txTotal;
        doc["remote_ack_total"] = remote.ackTotal;
    }
    doc["wifi_rssi"] = WiFi.RSSI();
    doc["free_heap"] = ESP.getFreeHeap();
    return true;
}

static void queueTelemetry(bool live)
{
    JsonDocument values;
    int64_t timestampMs = 0;
    if (!buildTelemetry(values, timestampMs)) return;
    if (live) {
        // Trạng thái quạt vừa đổi: dùng thời điểm hiện tại, không gán về thời điểm lấy mẫu.
        struct timeval tv;
        gettimeofday(&tv, nullptr);
        timestampMs = tv.tv_sec >= VALID_EPOCH ? static_cast<int64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000 : 0;
    }
    JsonDocument doc;
    if (timestampMs > 0) {
        doc["ts"] = timestampMs;
        doc["values"] = values;
    } else {
        // Chưa có giờ NTP thì server tự gán thời gian; gửi bù sẽ sai giờ nên không lưu lại.
        if (!s_connected.load()) return;
        doc = values;
    }
    std::string payload;
    serializeJson(doc, payload);
    if (s_backlog.size() >= BACKLOG_MAX) s_backlog.pop_front();
    s_backlog.push_back(std::move(payload));
}

static void flushBacklog()
{
    for (int i = 0; i < 5 && !s_backlog.empty(); ++i) {
        const std::string &payload = s_backlog.front();
        if (!s_mqtt.publish(TOPIC_TELEMETRY, reinterpret_cast<const uint8_t *>(payload.data()), payload.size(), false))
            return;
        s_backlog.pop_front();
    }
}

static void collectSamples()
{
    static uint32_t sentSeq = 0, pendingSeq = 0, pendingSince = 0;
    bool fanEvent = false, due = false;
    if (xSemaphoreTake(s_ctx->mutexContext, pdMS_TO_TICKS(100)) != pdTRUE) return;
    const uint32_t seq = s_ctx->sampleSeq;
    fanEvent = g_fanEventPending;
    g_fanEventPending = false;
    g_aiEventPending = false;
    if (seq != 0 && seq != sentSeq) {
        if (seq != pendingSeq) {
            pendingSeq = seq;
            pendingSince = millis();
        }
        due = s_ctx->ml.sampleSeq == seq || millis() - pendingSince >= ML_WAIT_MS;
    }
    xSemaphoreGive(s_ctx->mutexContext);
    if (due) {
        sentSeq = seq;
        queueTelemetry(false);
    }
    if (fanEvent) queueTelemetry(true);
}

// ---------------------------------------------------------------- Kết nối

static void loadServer()
{
    Coreiot_get_config(s_host, sizeof(s_host), s_token, sizeof(s_token));
    s_mqtt.disconnect();
    s_mqtt.setServer(s_host, COREIOT_PORT);
}

static bool connectServer()
{
    char clientId[32];
    snprintf(clientId, sizeof(clientId), "yolouno-%s", WiFi.macAddress().c_str());
    if (!s_mqtt.connect(clientId, s_token, nullptr)) {
        logLine("[COREIOT] Khong ket noi duoc %s (ma %d)", s_host, s_mqtt.state());
        return false;
    }
    s_mqtt.subscribe(TOPIC_ATTRIBUTES);
    s_mqtt.subscribe(TOPIC_ATTR_RESPONSE);
    s_mqtt.subscribe(TOPIC_RPC_REQUEST);
    s_mqtt.subscribe(TOPIC_FW_RESPONSE);
    logLine("[COREIOT] Da ket noi %s", s_host);

    JsonDocument doc;
    doc["mac"] = WiFi.macAddress().c_str();
    doc["lan_ip"] = WiFi.localIP().toString().c_str();
    doc["model_version"] = fan_model::MODEL_VERSION;
    doc["firmware"] = FW_VERSION;
    publishJson(TOPIC_ATTRIBUTES, doc);
    if (s_download.active()) s_download.requestAgain();
    else reportFirmware("UPDATED");
    s_mqtt.publish(TOPIC_ATTR_REQUEST, SHARED_KEYS);
    return true;
}

void task_coreiot(void *pvParameters)
{
    s_ctx = static_cast<SharedContext *>(pvParameters);
    s_mqtt.setBufferSize(FW_CHUNK_SIZE + 256);
    s_mqtt.setKeepAlive(30);
    s_mqtt.setSocketTimeout(5);
    s_mqtt.setCallback(onMessage);
    loadServer();
    uint32_t retryAt = 0, backoff = 2000;

    while (true) {
        if (s_reload.exchange(false)) {
            loadServer();
            retryAt = 0;
            backoff = 2000;
        }
        const bool online = WiFi.status() == WL_CONNECTED && s_mqtt.loop();
        s_connected.store(online);
        if (!online && WiFi.status() == WL_CONNECTED && s_token[0] != '\0'
                && static_cast<int32_t>(millis() - retryAt) >= 0) {
            if (connectServer()) {
                s_connected.store(true);
                backoff = 2000;
            } else {
                backoff = backoff >= 30000 ? 30000 : backoff * 2;
            }
            retryAt = millis() + backoff;
        }
        collectSamples();
        if (s_connected.load()) {
            flushBacklog();
            pollFirmware();
        }
        // Khi đang tải firmware thì quay vòng nhanh để không kéo dài thời gian cập nhật.
        xSemaphoreTake(s_ctx->semDBUpdate, pdMS_TO_TICKS(s_download.active() ? 2 : 20));
    }
}
