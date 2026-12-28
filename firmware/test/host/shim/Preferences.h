#pragma once
#include "Arduino.h"
// Lưu một khóa duy nhất ra file để giữ được qua lần "khởi động lại" giả lập.
class Preferences {
public:
    bool begin(const char *, bool) { return true; }
    void end() {}
    size_t getString(const char *, char *out, size_t n) {
        FILE *f = std::fopen("nvs_ota.txt", "r"); if (!f) return 0;
        const size_t r = std::fread(out, 1, n - 1, f); out[r] = 0; std::fclose(f); return r;
    }
    size_t putString(const char *, const char *v) { FILE *f = std::fopen("nvs_ota.txt", "w"); std::fputs(v, f); std::fclose(f); return std::strlen(v); }
};
