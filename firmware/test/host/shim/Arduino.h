// Lớp giả lập tối thiểu để chạy coreiot_client.cpp và fan.cpp trên Linux.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <string>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
typedef bool boolean;
typedef uint8_t byte;
#define PROGMEM
#define pgm_read_byte_near(p) (*(const uint8_t *)(p))
#define strnlen_P strnlen
#define F(x) x
#define HIGH 1
#define LOW 0
#define OUTPUT 1
uint32_t millis();
void delay(uint32_t ms);
inline void yield() {}
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
class String : public std::string {
public:
    String() {}
    String(const char *s) : std::string(s ? s : "") {}
    String(const std::string &s) : std::string(s) {}
    String(uint32_t v) : std::string(std::to_string(v)) {}
    bool isEmpty() const { return empty(); }
};
inline String operator+(const String &a, const String &b) { return String(static_cast<const std::string &>(a) + static_cast<const std::string &>(b)); }
inline String operator+(const String &a, const char *b) { return a + String(b); }
inline String operator+(const char *a, const String &b) { return String(a) + b; }
class Print {
public:
    virtual ~Print() {}
    virtual size_t write(uint8_t) = 0;
    virtual size_t write(const uint8_t *b, size_t n) { size_t i = 0; while (i < n && write(b[i])) ++i; return i; }
};
class Stream : public Print {
public:
    virtual int available() = 0;
    virtual int read() = 0;
    virtual int peek() = 0;
    virtual void flush() {}
};
struct SerialShim {
    void println(const char *s) { std::printf("%s\n", s); std::fflush(stdout); }
    void printf(const char *f, ...) { va_list a; va_start(a, f); std::vprintf(f, a); va_end(a); std::fflush(stdout); }
};
extern SerialShim Serial;
struct EspShim { uint32_t getFreeHeap() { return 0; } [[noreturn]] void restart(); };
extern EspShim ESP;
