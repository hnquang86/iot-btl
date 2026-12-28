// Chạy mã CoreIOT và bộ điều khiển quạt THẬT của firmware trên máy tính với cảm biến MÔ PHỎNG.
// Chỉ dùng để kiểm thử với server ThingsBoard/CoreIOT; số liệu tạo ra KHÔNG phải số liệu đo.
//
//   ./build.sh && ./sim <host> <token> <so_mau> <chu_ky_ms> [on_dinh|nong|mat_mang|mat_node|loi_cam_bien|ket_cam_bien]
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <thread>

#include "Arduino.h"
#include "Update.h"
#include "ai_telemetry.h"
#include "WiFi.h"
#include "coreiot_client.h"
#include "device_config.h"
#include "espnow_link.h"
#include "espnow_protocol.h"
#include "fan.h"
#include "fan_config.h"
#include "fan_predictor.h"
#include "risk_policy.h"
#include "shared_context.h"
#include "web_server.h"

SerialShim Serial;
EspShim ESP;
WiFiShim WiFi;
UpdateShim Update;
String global_fan_state = "OFF", global_fan_mode = "AUTO";
static const auto START = std::chrono::steady_clock::now();
static std::string host, token;
static std::atomic<bool> wifiUp{true}, linkDropped{false};
static std::mutex remoteMutex;
static espnow_proto::LinkStats stats;
static espnow_proto::SensorPacket lastPacket = {};
static uint32_t lastPacketMs = 0;
static std::recursive_mutex logMutex;

uint32_t millis() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - START).count(); }
void delay(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
void EspShim::restart() { std::printf("[SIM] ESP.restart()\n"); std::fflush(stdout); _exit(42); }
int WiFiShim::status() { return wifiUp ? WL_CONNECTED : 0; }
// Đặt SIM_WS_LOG=<file> để ghi lại dữ liệu WebSocket mà mạch gửi cho giao diện web.
void Webserver_sendata(String data)
{
    static FILE *file = getenv("SIM_WS_LOG") ? std::fopen(getenv("SIM_WS_LOG"), "w") : nullptr;
    if (file) { std::fprintf(file, "%s\n", data.c_str()); std::fflush(file); }
}
void serialLogLock() { logMutex.lock(); }
void serialLogUnlock() { logMutex.unlock(); }
void Coreiot_get_config(char *h, size_t hn, char *t, size_t tn) { snprintf(h, hn, "%s", host.c_str()); snprintf(t, tn, "%s", token.c_str()); }
bool fan_save_config(const FanConfig &c) { xSemaphoreTake(xMutexFanControl, portMAX_DELAY); fan_config = c; xSemaphoreGive(xMutexFanControl); return true; }

int WiFiClient::connect(const char *h, uint16_t port)
{
    addrinfo hints = {}, *list = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (!wifiUp || getaddrinfo(h, std::to_string(port).c_str(), &hints, &list) != 0) return 0;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    const bool ok = ::connect(fd, list->ai_addr, list->ai_addrlen) == 0;
    freeaddrinfo(list);
    if (!ok) stop();
    return ok;
}
size_t WiFiClient::write(const uint8_t *b, size_t n) { const ssize_t r = fd < 0 ? -1 : ::send(fd, b, n, MSG_NOSIGNAL); return r < 0 ? 0 : r; }
int WiFiClient::available() { uint8_t b[8192]; const ssize_t r = fd < 0 ? 0 : recv(fd, b, sizeof(b), MSG_PEEK | MSG_DONTWAIT); return r > 0 ? r : 0; }
int WiFiClient::read(uint8_t *b, size_t n) { return fd < 0 ? -1 : recv(fd, b, n, MSG_DONTWAIT); }
void WiFiClient::stop() { if (fd >= 0) close(fd); fd = -1; }
uint8_t WiFiClient::connected()
{
    if (fd < 0) return 0;
    if (linkDropped.exchange(false) || !wifiUp) { stop(); return 0; }
    uint8_t b;
    const ssize_t r = recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
    if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) { stop(); return 0; }
    return 1;
}

RemoteSnapshot EspNow_snapshot()
{
    std::lock_guard<std::mutex> lock(remoteMutex);
    RemoteSnapshot out;
    out.seen = lastPacketMs != 0;
    out.ageMs = millis() - lastPacketMs;
    out.online = out.seen && out.ageMs <= REMOTE_TIMEOUT_MS;
    out.valid = out.online && (lastPacket.flags & espnow_proto::SENSOR_FLAG_VALID);
    out.temperature = lastPacket.tempCenti / 100.0f;
    out.humidity = lastPacket.humiCenti / 100.0f;
    out.received = stats.received();
    out.lost = stats.lost();
    out.lossPercent = stats.lossPercent();
    return out;
}

int main(int argc, char **argv)
{
    if (argc < 5) { std::fprintf(stderr, "sim <host> <token> <so_mau> <chu_ky_ms> [on_dinh|nong|mat_mang|mat_node|loi_cam_bien|ket_cam_bien]\n"); return 2; }
    signal(SIGPIPE, SIG_IGN);
    host = argv[1];
    token = argv[2];
    const int samples = atoi(argv[3]), period = atoi(argv[4]);
    const std::string scenario = argc > 5 ? argv[5] : "on_dinh";

    static SharedContext ctx = {};
    ctx.mutexContext = xSemaphoreCreateMutex();
    ctx.semLEDUpdate = xSemaphoreCreateBinary();
    ctx.semNeoUpdate = xSemaphoreCreateBinary();
    ctx.semDBUpdate = xSemaphoreCreateBinary();
    ctx.lcdState = 1;
    snprintf(ctx.bootId, sizeof(ctx.bootId), "sim%08x", static_cast<unsigned>(time(nullptr)));
    static FanPredictor predictor;
    std::printf("[SIM] mo hinh INT8: %s\n", predictor.begin() ? "san sang" : "LOI");
    std::thread(task_fan, &ctx).detach();
    std::thread(task_coreiot, &ctx).detach();

    // Điều kiện phòng có thể đổi bằng biến môi trường để so sánh các chế độ quạt.
    const auto env = [](const char *name, float value) { const char *text = getenv(name); return text ? strtof(text, nullptr) : value; };
    const float hotT = env("SIM_T_NONG", 30.6f), hotH = env("SIM_H_NONG", 74.0f);
    const float coolT = env("SIM_T_MAT", 27.6f), coolH = env("SIM_H_MAT", 68.0f);
    float t = env("SIM_T0", 28.6f), h = env("SIM_H0", 71.0f);
    for (int i = 1; i <= samples; ++i) {
        const float phase = static_cast<float>(i) / samples;
        t += ((fan_commanded_on() ? coolT : hotT) - t) * 0.03f;
        h += ((fan_commanded_on() ? coolH : hotH) - h) * 0.03f;
        const float noise = 0.04f * std::sin(i * 1.7f);
        float rt = t + 0.6f, rh = h - 1.5f;
        // Cảm biến của node từ xa treo ở giá trị cũ: vẫn gửi đều nên chỉ AI trên gateway nhận ra được.
        static float stuckT = 0, stuckH = 0;
        const bool stuck = scenario == "ket_cam_bien" && phase > 0.4f && phase < 0.75f;
        if (!stuck) { stuckT = rt + noise; stuckH = rh; }
        if (scenario == "nong" && phase > 0.3f && phase < 0.65f) { rt = 34.5f; rh = 70.0f; }
        if (scenario == "mat_mang") {
            const bool up = !(phase > 0.3f && phase < 0.6f);
            if (wifiUp && !up) linkDropped = true;
            wifiUp = up;
        }
        {
            std::lock_guard<std::mutex> lock(remoteMutex);
            espnow_proto::SensorPacket packet = {}, parsed;
            packet.bootId = 1;
            packet.seq = i;
            const bool nodeOff = scenario == "mat_node" && phase > 0.3f && phase < 0.75f;
            espnow_proto::set_reading(packet, stuck ? stuckT : rt + noise, stuck ? stuckH : rh, true);
            espnow_proto::seal(packet, espnow_proto::TYPE_SENSOR);
            if (!nodeOff && espnow_proto::parse(reinterpret_cast<uint8_t *>(&packet), sizeof(packet), espnow_proto::TYPE_SENSOR, parsed)) {
                stats.accept(parsed.bootId, parsed.seq);
                lastPacket = parsed;
                lastPacketMs = millis();
            }
        }
        timeval tv;
        gettimeofday(&tv, nullptr);
        xSemaphoreTake(ctx.mutexContext, portMAX_DELAY);
        ctx.temperature = t + noise;
        ctx.humidity = h;
        const bool dhtOk = !(scenario == "loi_cam_bien" && phase > 0.5f);
        ctx.dhtSampleValid = dhtOk;
        ctx.fanOnAtSample = fan_commanded_on();
        ctx.dhtSampledAtMs = millis();
        ++ctx.sampleSeq;
        ctx.lcdState = risk_final_safety_label(t, h);
        ctx.timestampReal = tv.tv_sec;
        ctx.timestampRealUs = tv.tv_usec;
        // Mô hình cần bước thời gian khoảng 5 s, nên khi chạy nhanh thì đưa mốc thời gian giả định.
        ctx.ml = predictor.evaluate(ctx.temperature, ctx.humidity, dhtOk, ctx.fanOnAtSample, i * 5000U, ctx.sampleSeq, i * 5000U,
                                    [] { return static_cast<unsigned long>(millis()) * 1000UL; });
        ctx.ml.sampledAtMs = ctx.dhtSampledAtMs;
        xSemaphoreGive(ctx.mutexContext);
        xSemaphoreGive(ctx.semDBUpdate);
        JsonDocument web;
        if (ai_snapshot_to_json(&ctx, web)) {
            web["soil_moisture"] = 46;
            web["lcd_state"] = ctx.lcdState;
            std::string text;
            serializeJson(web, text);
            Webserver_sendata(text);
        }
        delay(period);
    }
    delay(2000);
    std::printf("[SIM] xong\n");
    std::fflush(stdout);
    _exit(0);
}
