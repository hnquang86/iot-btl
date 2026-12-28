#pragma once
#include "Arduino.h"
class IPAddress {
public:
    IPAddress() {}
    IPAddress(uint8_t, uint8_t, uint8_t, uint8_t) {}
    String toString() const { return "127.0.0.1"; }
};
