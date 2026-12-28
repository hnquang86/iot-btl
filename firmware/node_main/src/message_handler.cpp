#include "message_handler.h"
#include <ArduinoJson.h>
#include "device_config.h"
#include "coreiot_client.h"
#include "web_server.h"

void handleWebSocketMessage(String message)
{
    JsonDocument doc;

    DeserializationError error = deserializeJson(doc, message);
    if (error) {
        return;
    }
    JsonObject value = doc["value"];
    // GPIO outputs are owned by their control tasks; never write arbitrary pins here.
    if (doc["page"] == "setting") {
        String WIFI_SSID = value["ssid"] | String("");
        String WIFI_PASS = value["password"] | String("");
        String host = value["server"] | String("");
        String token = value["token"] | String("");
        host.trim();
        token.trim();
        if (WIFI_SSID.length() > 32 || WIFI_PASS.length() > 64 || host.length() > 128 || token.length() > 128
            || host.indexOf('/') >= 0) return;

        if (!host.isEmpty() || !token.isEmpty()) {
            Coreiot_save_config(host, token);
            CoreIot_reload();
        }

        Webserver_sendata("{\"status\":\"OK\",\"page\":\"setting_saved\"}");

        if (!WIFI_SSID.isEmpty()) {
            Serial.println("SSID: " + WIFI_SSID);
            Save_wifi_to_list(WIFI_SSID, WIFI_PASS);
            Save_info_File(WIFI_SSID, WIFI_PASS);
        }
    }
}
