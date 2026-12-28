#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>

bool check_info_File(bool check);
void Delete_info_File();
void Save_info_File(String ssid, String pass);
void Save_sta_ip_File(String ip);

void Load_wifi_list(JsonDocument &doc);
bool Lookup_wifi_pass(const String &ssid, String &pass);
void Save_wifi_to_list(String ssid, String pass);
void Save_info_NoRestart(String ssid, String pass);

// Máy chủ và token CoreIOT. Giá trị lưu trên web được ưu tiên hơn secrets.h.
void Coreiot_get_config(char *host, size_t hostSize, char *token, size_t tokenSize);
// token rỗng nghĩa là giữ nguyên token đang dùng.
void Coreiot_save_config(const String &host, const String &token);
