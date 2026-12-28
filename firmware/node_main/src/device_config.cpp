#include "device_config.h"
#include "fan_config.h"
#include "LittleFS.h"
#include "shared_context.h"
#include "wifi_manager.h"
#include "secrets.h"

static String s_coreiotHost = COREIOT_HOST;
static String s_coreiotToken = COREIOT_TOKEN;
static SemaphoreHandle_t s_coreiotMutex = xSemaphoreCreateMutex();
static void Load_coreiot_config();

static void Load_info_File()
{
    if (!LittleFS.exists("/info.dat")) return;

    File file = LittleFS.open("/info.dat", "r");
    if (!file) return;

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, file);
    file.close();
    if (error) return;

    wifi_ssid = doc["WIFI_SSID"].as<String>();
    wifi_pass = doc["WIFI_PASS"].as<String>();
}

void Delete_info_File()
{
    fan_reset_config();
    if (LittleFS.exists("/info.dat")) {
        LittleFS.remove("/info.dat");
    }
    if (LittleFS.exists("/wifi_list.json")) {
        LittleFS.remove("/wifi_list.json");
    }
    if (LittleFS.exists("/coreiot.json")) {
        LittleFS.remove("/coreiot.json");
    }

    Serial.println("Factory reset completed. Rebooting...");
    Serial.flush();
    delay(100);
    ESP.restart();
}

void Save_info_File(String ssid, String pass)
{
    Save_info_NoRestart(ssid, pass);
    ESP.restart();
}

bool check_info_File(bool check)
{
    if (!check) {
        if (!LittleFS.begin(true)) {
            return false;
        }
        Load_info_File();
        Load_coreiot_config();
    }

    if (wifi_ssid.isEmpty()) {
        if (!check) {
            startAP();
        }
        return false;
    }
    return true;
}

void Save_sta_ip_File(String ip)
{
    if (!LittleFS.exists("/info.dat")) return;

    File file = LittleFS.open("/info.dat", "r");
    if (!file) return;

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, file);
    file.close();
    if (error) return;

    doc["STA_IP"] = ip;

    File configFile = LittleFS.open("/info.dat", "w");
    if (configFile) {
        serializeJson(doc, configFile);
        configFile.close();
    }
}

void Load_wifi_list(JsonDocument &doc)
{
    if (!LittleFS.exists("/wifi_list.json")) return;
    File file = LittleFS.open("/wifi_list.json", "r");
    if (!file) return;
    deserializeJson(doc, file);
    file.close();
}

bool Lookup_wifi_pass(const String &ssid, String &pass)
{
    JsonDocument doc;
    Load_wifi_list(doc);
    if (!doc.is<JsonArray>()) return false;
    for (JsonObject item : doc.as<JsonArray>()) {
        if (item["ssid"].as<String>() == ssid) {
            pass = item["pass"].as<String>();
            return true;
        }
    }
    return false;
}

void Save_wifi_to_list(String ssid, String pass)
{
    JsonDocument doc;
    Load_wifi_list(doc);

    if (!doc.is<JsonArray>()) {
        doc.clear();
        doc.to<JsonArray>();
    }
    JsonArray arr = doc.as<JsonArray>();

    // If the SSID already exists, update only the password and keep its current position.
    for (JsonObject item : arr) {
        if (item["ssid"].as<String>() == ssid) {
            item["pass"] = pass;
            File f = LittleFS.open("/wifi_list.json", "w");
            if (f) { serializeJson(doc, f); f.close(); }
            return;
        }
    }

    // Prepend new SSIDs so the most recently used network appears first.
    JsonDocument newDoc;
    JsonArray newArr = newDoc.to<JsonArray>();

    JsonObject newEntry = newArr.add<JsonObject>();
    newEntry["ssid"] = ssid;
    newEntry["pass"] = pass;

    for (JsonObject item : arr) {
        JsonObject copy = newArr.add<JsonObject>();
        copy["ssid"] = item["ssid"].as<String>();
        copy["pass"] = item["pass"].as<String>();
    }

    File f = LittleFS.open("/wifi_list.json", "w");
    if (f) { serializeJson(newDoc, f); f.close(); }
}

static void Load_coreiot_config()
{
    File file = LittleFS.exists("/coreiot.json") ? LittleFS.open("/coreiot.json", "r") : File();
    if (!file) return;
    JsonDocument doc;
    const DeserializationError error = deserializeJson(doc, file);
    file.close();
    if (error) return;
    const String host = doc["host"] | String("");
    const String token = doc["token"] | String("");
    if (!host.isEmpty()) s_coreiotHost = host;
    if (!token.isEmpty()) s_coreiotToken = token;
}

void Coreiot_get_config(char *host, size_t hostSize, char *token, size_t tokenSize)
{
    xSemaphoreTake(s_coreiotMutex, portMAX_DELAY);
    strlcpy(host, s_coreiotHost.c_str(), hostSize);
    strlcpy(token, s_coreiotToken.c_str(), tokenSize);
    xSemaphoreGive(s_coreiotMutex);
}

void Coreiot_save_config(const String &host, const String &token)
{
    xSemaphoreTake(s_coreiotMutex, portMAX_DELAY);
    if (!host.isEmpty()) s_coreiotHost = host;
    if (!token.isEmpty()) s_coreiotToken = token;
    JsonDocument doc;
    doc["host"] = s_coreiotHost;
    doc["token"] = s_coreiotToken;
    File file = LittleFS.open("/coreiot.json", "w");
    if (file) {
        serializeJson(doc, file);
        file.close();
    }
    xSemaphoreGive(s_coreiotMutex);
}

void Save_info_NoRestart(String ssid, String pass)
{
    wifi_ssid = ssid;
    wifi_pass = pass;
    JsonDocument doc;
    doc["WIFI_SSID"] = ssid;
    doc["WIFI_PASS"] = pass;
    File configFile = LittleFS.open("/info.dat", "w");
    if (configFile) {
        serializeJson(doc, configFile);
        configFile.close();
    }
}
