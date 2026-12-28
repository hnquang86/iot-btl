#pragma once
#include <cstdio>
struct UpdateShim {
    FILE *file = nullptr; size_t size = 0, written = 0;
    bool begin(size_t n) { if (n == 0 || n > 3342336) return false; file = std::fopen("ota_received.bin", "wb"); size = n; written = 0; return file; }
    size_t write(uint8_t *d, size_t n) { written += n; return std::fwrite(d, 1, n, file); }
    bool end(bool) { std::fclose(file); file = nullptr; return written == size; }
    void abort() { if (file) std::fclose(file); file = nullptr; }
};
extern UpdateShim Update;
