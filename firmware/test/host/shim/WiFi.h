#pragma once
#include "Client.h"
enum { WL_CONNECTED = 3 };
struct WiFiShim {
    int status();
    String macAddress() { return "02:00:00:00:00:01"; }
    IPAddress localIP() { return IPAddress(); }
    int RSSI() { return 0; }
};
extern WiFiShim WiFi;
class WiFiClient : public Client {
public:
    int connect(IPAddress, uint16_t) override { return 0; }
    int connect(const char *host, uint16_t port) override;
    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t *b, size_t n) override;
    int available() override;
    int read() override { uint8_t b; return read(&b, 1) == 1 ? b : -1; }
    int read(uint8_t *b, size_t n) override;
    int peek() override { return -1; }
    void stop() override;
    uint8_t connected() override;
    operator bool() override { return fd >= 0; }
private:
    int fd = -1;
};
