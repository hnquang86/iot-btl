#include "web_server.h"
#include "shared_context.h"
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <AsyncTCP.h>
#include <AsyncJson.h>
#include <ArduinoJson.h>
#include <ElegantOTA.h>
#include "LittleFS.h"
#include <esp_system.h>
#include "fan.h"
#include "fan_config.h"
#include "device_config.h"
#include "message_handler.h"
#include "secrets.h"
#include "input_safety.h"
#include "ai_telemetry.h"
#include "coreiot_client.h"
#include "espnow_link.h"
#include "version.h"

static SharedContext *s_context = nullptr;
void Webserver_init_context(SharedContext *ctx) { s_context = ctx; }

static bool isAPMode()
{
    return (WiFi.getMode() == WIFI_AP) || (WiFi.getMode() == WIFI_AP_STA && WiFi.status() != WL_CONNECTED);
}

static bool requireDeviceAuth(AsyncWebServerRequest *request, uint32_t *maxWsSessionMs = nullptr)
{
    if (maxWsSessionMs != nullptr) *maxWsSessionMs = 300000U;
    // In AP mode, access is protected by WPA2 so captive portal assistants can open setup.
    if (isAPMode()) return true;

    if (!request->authenticate(DEVICE_HTTP_USER, DEVICE_HTTP_PASS)) {
        request->requestAuthentication();
        return false;
    }
    return true;
}

static AsyncWebServer server(80);
static AsyncWebSocket ws("/ws");
static bool webserver_isrunning = false;
static bool webserver_handlers_registered = false;

String global_fan_state = "OFF";
String global_fan_mode = "AUTO";

static String s_wsToken = "";
static unsigned long s_wsTokenUntil = 0;
static uint32_t s_wsSessionUntil = 0;
static uint32_t s_wsAuthIds[8] = {0};
static uint32_t s_wsAuthUntil[8] = {0};
static portMUX_TYPE s_wsAuthMux = portMUX_INITIALIZER_UNLOCKED;

static bool wsIsAuth(uint32_t id)
{
    bool authorized = false;
    const uint32_t now = millis();
    portENTER_CRITICAL(&s_wsAuthMux);
    for (int i = 0; i < 8; i++)
        if (s_wsAuthIds[i] == id) authorized = static_cast<int32_t>(now - s_wsAuthUntil[i]) < 0;
    portEXIT_CRITICAL(&s_wsAuthMux);
    return authorized;
}

static void wsSetAuth(uint32_t id, bool on)
{
    portENTER_CRITICAL(&s_wsAuthMux);
    for (int i = 0; i < 8; i++) if (s_wsAuthIds[i] == id) s_wsAuthIds[i] = 0;
    if (on) for (int i = 0; i < 8; i++) if (s_wsAuthIds[i] == 0) {
        s_wsAuthUntil[i] = s_wsSessionUntil;
        s_wsAuthIds[i] = id;
        break;
    }
    portEXIT_CRITICAL(&s_wsAuthMux);
}

void Webserver_sendata(String data)
{
    uint32_t ids[8];
    portENTER_CRITICAL(&s_wsAuthMux);
    memcpy(ids, s_wsAuthIds, sizeof(ids));
    portEXIT_CRITICAL(&s_wsAuthMux);
    // Send by ID through the library's locked API rather than iterating the client list directly.
    for (uint32_t id : ids) {
        if (id == 0) continue;
        if (wsIsAuth(id)) ws.text(id, data);
        else {
            ws.close(id, 4001, "authentication expired");
            wsSetAuth(id, false);
        }
    }
}

static void onEvent(AsyncWebSocket *wsServer, AsyncWebSocketClient *client, AwsEventType type, void *arg, uint8_t *data, size_t len)
{
    (void)wsServer;
    if (type == WS_EVT_CONNECT) {
        Serial.printf("WebSocket client #%u connected from %s\n", client->id(), client->remoteIP().toString().c_str());
    } else if (type == WS_EVT_DISCONNECT) {
        wsSetAuth(client->id(), false);
        Serial.printf("WebSocket client #%u disconnected\n", client->id());
    } else if (type == WS_EVT_DATA) {
        AwsFrameInfo *info = static_cast<AwsFrameInfo *>(arg);

        if (info != nullptr && info->opcode == WS_TEXT &&
            websocket_frame_is_complete(info->final, info->index, info->len, len))
        {
            String message;
            if (!message.concat(reinterpret_cast<const char *>(data), len)) return;

            JsonDocument hdr;
            if (deserializeJson(hdr, message) != DeserializationError::Ok) return;
            String page = hdr["page"] | String("");
            if (page == "auth") {
                String tk = hdr["token"] | String("");
                if (!s_wsToken.isEmpty() && tk == s_wsToken && static_cast<long>(millis() - s_wsTokenUntil) < 0) {
                    wsSetAuth(client->id(), true);
                    s_wsToken = "";
                    if (wsIsAuth(client->id()) && xSemaphoreTake(xMutexFanControl, pdMS_TO_TICKS(200)) == pdTRUE) {
                        String initMsg = "{\"fan_state\":\"" + global_fan_state + "\",\"fan_mode\":\"" + global_fan_mode + "\"}";
                        xSemaphoreGive(xMutexFanControl);
                        client->text(initMsg);
                    }
                }
                return;
            }
            if (!wsIsAuth(client->id())) return;
            handleWebSocketMessage(message);
        }
    }
}

static void registerWebServerHandlers()
{
    if (webserver_handlers_registered) return;
    ws.onEvent(onEvent);
    server.addHandler(&ws);

    server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireDeviceAuth(request)) return;
        request->send(LittleFS, "/dashboard.html", "text/html");
    });

    server.on("/dashboard.html", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireDeviceAuth(request)) return;
        request->send(LittleFS, "/dashboard.html", "text/html");
    });

    server.serveStatic("/", LittleFS, "/")
        .setDefaultFile("dashboard.html")
        .setFilter([](AsyncWebServerRequest *request) {
            String u = request->url();
            u.toLowerCase();
            return !(u == "/dashboard.html" ||
                     u.indexOf("info.dat") >= 0 ||
                     u.indexOf("wifi_list.json") >= 0 ||
                     u.indexOf("coreiot.json") >= 0 ||
                     u.indexOf("fan.json") >= 0);
        });

    server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireDeviceAuth(request)) return;
        if (xMutexFanControl == nullptr ||
            xSemaphoreTake(xMutexFanControl, pdMS_TO_TICKS(200)) != pdTRUE) {
            request->send(503, "text/plain", "fan control unavailable");
            return;
        }
        JsonDocument doc;
        doc["is_ap_mode"] = isAPMode();
        doc["fan_state"] = global_fan_state;
        doc["fan_mode"] = global_fan_mode;
        doc["fan_reason"] = fan_last_reason;
        doc["fan_decision_sample_seq"] = fan_decision_sample_seq;
        doc["fan_decided_uptime_ms"] = fan_decided_uptime_ms;
        xSemaphoreGive(xMutexFanControl);
        String payload;
        serializeJson(doc, payload);
        auto *response = request->beginResponse(200, "application/json", payload);
        response->addHeader("Cache-Control", "no-store");
        request->send(response);
    });

    server.on("/api/ai-status", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireDeviceAuth(request)) return;
        JsonDocument doc;
        if (!ai_snapshot_to_json(s_context, doc) || !xMutexFanControl ||
                xSemaphoreTake(xMutexFanControl, pdMS_TO_TICKS(200)) != pdTRUE) {
            request->send(503, "text/plain", "status unavailable");
            return;
        }
        doc["fan_state"] = global_fan_state;
        doc["fan_mode"] = global_fan_mode;
        doc["fan_reason"] = fan_last_reason;
        doc["fan_decision_sample_seq"] = fan_decision_sample_seq;
        doc["fan_decided_uptime_ms"] = fan_decided_uptime_ms;
        xSemaphoreGive(xMutexFanControl);
        String payload;
        serializeJson(doc, payload);
        auto *response = request->beginResponse(200, "application/json", payload);
        response->addHeader("Cache-Control", "no-store");
        request->send(response);
    });

    server.on("/api/fan-config", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireDeviceAuth(request)) return;
        if (xMutexFanControl == nullptr ||
            xSemaphoreTake(xMutexFanControl, pdMS_TO_TICKS(200)) != pdTRUE) {
            request->send(503, "text/plain", "fan control unavailable");
            return;
        }
        const FanConfig config = fan_config;
        xSemaphoreGive(xMutexFanControl);
        JsonDocument doc;
        fan_config_to_json(config, doc);
        String payload;
        serializeJson(doc, payload);
        auto *response = request->beginResponse(200, "application/json", payload);
        response->addHeader("Cache-Control", "no-store");
        request->send(response);
    });

    auto *fanConfigHandler = new AsyncCallbackJsonWebHandler("/api/fan-config",
        [](AsyncWebServerRequest *request, JsonVariant &json) {
            if (!requireDeviceAuth(request)) return;
            FanConfig config;
            if (!fan_config_from_json(json, config)) {
                request->send(400, "application/json",
                    "{\"error\":\"Use numeric temperatures -40..80 C, humidity 0..100%, OFF < ON, activation_logic any or all\"}");
                return;
            }
            if (!fan_save_config(config)) {
                request->send(503, "application/json", "{\"error\":\"Could not persist FAN settings; previous settings retained\"}");
                return;
            }
            // A subsequent GET provides the canonical persisted values if needed.
            JsonDocument doc;
            fan_config_to_json(config, doc);
            String payload;
            serializeJson(doc, payload);
            request->send(200, "application/json", payload);
        });
    fanConfigHandler->setMethod(HTTP_POST);
    fanConfigHandler->setMaxContentLength(512);
    server.addHandler(fanConfigHandler);

    server.on("/api/ws-token", HTTP_GET, [](AsyncWebServerRequest *request) {
        uint32_t sessionDurationMs = 0;
        if (!requireDeviceAuth(request, &sessionDurationMs)) return;
        char buf[33];
        snprintf(buf, sizeof(buf), "%08x%08x%08x%08x",
                 static_cast<unsigned>(esp_random()), static_cast<unsigned>(esp_random()),
                 static_cast<unsigned>(esp_random()), static_cast<unsigned>(esp_random()));
        s_wsToken = String(buf);
        s_wsTokenUntil = millis() + 30000UL;
        s_wsSessionUntil = millis() + sessionDurationMs;
        request->send(200, "application/json", "{\"token\":\"" + s_wsToken + "\"}");
    });

    server.on("/toggle-fan", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireDeviceAuth(request)) return;
        String temp_state;
        bool has_param = request->hasParam("state");
        if (has_param) {
            temp_state = request->getParam("state")->value();
            temp_state.toUpperCase();
            if (temp_state != "ON" && temp_state != "OFF") {
                request->send(400, "text/plain", "invalid state");
                return;
            }
        }

        const bool on = has_param ? temp_state == "ON" : !fan_commanded_on();
        if (!fan_request_state(on)) {
            request->send(503, "text/plain", "fan control unavailable");
            return;
        }
        const String requestedState = on ? "ON" : "OFF";
        // Only task_fan publishes applied output; HTTP acknowledges the request.
        auto *response = request->beginResponse(202, "text/plain", requestedState);
        response->addHeader("Cache-Control", "no-store");
        request->send(response);
    });

    server.on("/set-mode", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireDeviceAuth(request)) return;
        String temp_mode;
        bool has_param = request->hasParam("mode");
        if (has_param) {
            temp_mode = request->getParam("mode")->value();
            temp_mode.toUpperCase();
            if (temp_mode != "AUTO" && temp_mode != "SHADOW" && temp_mode != "AI" && temp_mode != "MANUAL") {
                request->send(400, "text/plain", "invalid mode");
                return;
            }
        }

        if (!has_param) {
            if (xSemaphoreTake(xMutexFanControl, pdMS_TO_TICKS(200)) != pdTRUE) {
                request->send(503, "text/plain", "fan control unavailable");
                return;
            }
            temp_mode = fan_requested_mode == FanMode::Manual ? "AUTO" : "MANUAL";
            xSemaphoreGive(xMutexFanControl);
        }
        const FanMode requested = temp_mode == "MANUAL" ? FanMode::Manual
            : temp_mode == "AI" ? FanMode::Ai : temp_mode == "SHADOW" ? FanMode::Shadow : FanMode::Auto;
        if (!fan_request_mode(requested)) {
            request->send(409, "text/plain", "Save a valid AUTO fallback configuration first");
            return;
        }
        const String current_mode = fan_mode_name(requested);

        // task_fan records both mode and applied-output changes in telemetry.
        auto *response = request->beginResponse(202, "text/plain", current_mode);
        response->addHeader("Cache-Control", "no-store");
        request->send(response);
    });

    server.on("/api/wifi-list", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireDeviceAuth(request)) return;
        JsonDocument src;
        Load_wifi_list(src);
        JsonDocument outDoc;
        JsonArray arr = outDoc.to<JsonArray>();
        if (src.is<JsonArray>()) {
            for (JsonObject item : src.as<JsonArray>()) {
                JsonObject o = arr.add<JsonObject>();
                o["ssid"] = item["ssid"];
            }
        }
        String out;
        serializeJson(outDoc, out);
        request->send(200, "application/json", out);
    });

    // Không bao giờ trả token về trình duyệt, chỉ cho biết đã có hay chưa.
    server.on("/api/coreiot", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireDeviceAuth(request)) return;
        char host[129], token[129];
        Coreiot_get_config(host, sizeof(host), token, sizeof(token));
        JsonDocument doc;
        doc["host"] = host;
        doc["token_set"] = token[0] != '\0';
        doc["connected"] = CoreIot_connected();
        doc["firmware"] = FW_VERSION;
        String out;
        serializeJson(doc, out);
        request->send(200, "application/json", out);
    });

    server.on("/api/remote", HTTP_GET, [](AsyncWebServerRequest *request) {
        if (!requireDeviceAuth(request)) return;
        const RemoteSnapshot remote = EspNow_snapshot();
        JsonDocument doc;
        doc["online"] = remote.online;
        if (remote.valid) {
            doc["temperature"] = remote.temperature;
            doc["humidity"] = remote.humidity;
        }
        if (remote.seen) {
            doc["age_ms"] = remote.ageMs;
            doc["rssi"] = remote.rssi;
            doc["loss_pct"] = remote.lossPercent;
            doc["rtt_ms"] = remote.rttUs / 1000.0f;
        }
        String out;
        serializeJson(doc, out);
        request->send(200, "application/json", out);
    });

    auto *wifiSwitchHandler = new AsyncCallbackJsonWebHandler("/api/wifi-switch",
        [](AsyncWebServerRequest *request, JsonVariant &doc) {
            if (!requireDeviceAuth(request)) return;
            String ssid = doc["ssid"] | String("");
            String pass = doc["pass"] | String("");
            if (ssid.isEmpty() || ssid.length() > 32 || pass.length() > 64) {
                request->send(400, "application/json", "{\"error\":\"invalid wifi credentials\"}");
                return;
            }
            if (pass.isEmpty()) Lookup_wifi_pass(ssid, pass);
            if (xSemaphoreTake(g_wifiSwitchMutex, pdMS_TO_TICKS(20)) != pdTRUE) {
                request->send(503, "application/json", "{\"error\":\"wifi configuration busy\"}");
                return;
            }
            if (g_wifiSwitchFlag) {
                xSemaphoreGive(g_wifiSwitchMutex);
                request->send(409, "application/json", "{\"error\":\"wifi switch pending\"}");
                return;
            }
            g_wifiSwitchSSID = ssid;
            g_wifiSwitchPass = pass;
            g_wifiSwitchFlag = true;
            xSemaphoreGive(g_wifiSwitchMutex);
            request->send(200, "application/json", "{\"ok\":true}");
        });
    wifiSwitchHandler->setMethod(HTTP_POST);
    wifiSwitchHandler->setMaxContentLength(1024);
    server.addHandler(wifiSwitchHandler);

    // Captive portal redirect endpoints for iOS, Android, and Windows.
    auto captiveRedirect = [](AsyncWebServerRequest *request) {
        request->redirect("http://192.168.4.1/");
    };
    server.on("/hotspot-detect.html", HTTP_GET, captiveRedirect);
    server.on("/generate_204", HTTP_GET, captiveRedirect);
    server.on("/gen_204", HTTP_GET, captiveRedirect);
    server.on("/ncsi.txt", HTTP_GET, captiveRedirect);
    server.on("/connecttest.txt", HTTP_GET, captiveRedirect);
    server.on("/redirect", HTTP_GET, captiveRedirect);
    server.on("/canonical.html", HTTP_GET, captiveRedirect);
    server.on("/success.txt", HTTP_GET, captiveRedirect);

    server.onNotFound([](AsyncWebServerRequest *request) {
        String url = request->url();
        if (url.endsWith(".ico") || url.endsWith(".png") || url.endsWith(".jpg") ||
            url.endsWith(".css") || url.endsWith(".js") || url.endsWith(".map") ||
            url == "/" || url == "/dashboard.html") {
            request->send(404, "text/plain", "Not found");
            return;
        }
        if (isAPMode()) {
            request->redirect("http://192.168.4.1/");
        } else {
            request->send(404, "text/plain", "Not found");
        }
    });

    ElegantOTA.begin(&server, DEVICE_HTTP_USER, DEVICE_HTTP_PASS);
    webserver_handlers_registered = true;
}

static void startWebServer()
{
    // end() stops the listener but retains its handlers. Register them only once
    // so WiFi reconnects cannot accumulate routes or own the static ws twice.
    registerWebServerHandlers();
    server.begin();
    webserver_isrunning = true;
}

void Webserver_stop()
{
    ws.closeAll();
    server.end();
    webserver_isrunning = false;
}

void Webserver_reconnect()
{
    if (!webserver_isrunning) {
        startWebServer();
    }
    ElegantOTA.loop();
}
