// Phần xử lý giao thức CoreIOT/ThingsBoard không phụ thuộc phần cứng (T11, T14).
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

namespace coreiot {

constexpr char TOPIC_TELEMETRY[] = "v1/devices/me/telemetry";
constexpr char TOPIC_ATTRIBUTES[] = "v1/devices/me/attributes";
constexpr char TOPIC_ATTR_REQUEST[] = "v1/devices/me/attributes/request/1";
constexpr char TOPIC_ATTR_RESPONSE[] = "v1/devices/me/attributes/response/+";
constexpr char TOPIC_ATTR_RESPONSE_PREFIX[] = "v1/devices/me/attributes/response/";
constexpr char TOPIC_RPC_REQUEST[] = "v1/devices/me/rpc/request/+";
constexpr char TOPIC_RPC_REQUEST_PREFIX[] = "v1/devices/me/rpc/request/";
constexpr char TOPIC_RPC_RESPONSE_PREFIX[] = "v1/devices/me/rpc/response/";
constexpr char TOPIC_FW_RESPONSE[] = "v2/fw/response/+/chunk/+";
constexpr char TOPIC_FW_RESPONSE_PREFIX[] = "v2/fw/response/";
constexpr uint32_t FW_CHUNK_SIZE = 4096;

inline bool starts_with(const char *text, const char *prefix)
{
    return std::strncmp(text, prefix, std::strlen(prefix)) == 0;
}

inline bool parse_uint(const char *text, const char **end, uint32_t &value)
{
    if (!std::isdigit(static_cast<unsigned char>(*text))) return false;
    char *stop = nullptr;
    value = static_cast<uint32_t>(std::strtoul(text, &stop, 10));
    *end = stop;
    return true;
}

// "v2/fw/response/{requestId}/chunk/{index}"
inline bool parse_fw_topic(const char *topic, uint32_t &requestId, uint32_t &chunk)
{
    if (!starts_with(topic, TOPIC_FW_RESPONSE_PREFIX)) return false;
    const char *p = topic + std::strlen(TOPIC_FW_RESPONSE_PREFIX);
    if (!parse_uint(p, &p, requestId) || !starts_with(p, "/chunk/")) return false;
    p += std::strlen("/chunk/");
    return parse_uint(p, &p, chunk) && *p == '\0';
}

inline bool is_sha256_hex(const std::string &text)
{
    if (text.size() != 64) return false;
    for (char c : text)
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    return true;
}

// Theo dõi việc tải firmware theo từng chunk: đúng thứ tự, có gửi lại khi quá hạn.
class FwDownload {
public:
    enum class Result { Ignored, Accepted, Complete, Error };
    static constexpr uint32_t TIMEOUT_MS = 8000;
    static constexpr uint8_t MAX_RETRIES = 5;
    // CoreIOT giới hạn số bản tin mỗi thiết bị, nên giãn cách các yêu cầu (tối đa khoảng 400/phút).
    static constexpr uint32_t MIN_INTERVAL_MS = 150;

    bool begin(uint32_t requestId, uint32_t size)
    {
        if (size == 0) return false;
        *this = FwDownload();
        active_ = true;
        requestId_ = requestId;
        size_ = size;
        needRequest_ = true;
        return true;
    }
    void stop() { active_ = false; }
    bool active() const { return active_; }
    uint32_t requestId() const { return requestId_; }
    uint32_t nextChunk() const { return next_; }
    uint32_t received() const { return received_; }
    uint32_t size() const { return size_; }
    uint32_t retries() const { return retriesTotal_; }
    int percent() const { return size_ ? static_cast<int>(100ULL * received_ / size_) : 0; }

    // true nếu cần gửi yêu cầu cho nextChunk(); failed = true khi hết số lần thử.
    bool poll(uint32_t now, bool &failed)
    {
        failed = false;
        if (!active_) return false;
        if (!needRequest_ && now - requestedAt_ < TIMEOUT_MS) return false;
        if (needRequest_ && next_ > 0 && now - requestedAt_ < MIN_INTERVAL_MS) return false;
        if (!needRequest_) {
            if (++retry_ > MAX_RETRIES) {
                active_ = false;
                failed = true;
                return false;
            }
            ++retriesTotal_;
        }
        needRequest_ = false;
        requestedAt_ = now;
        return true;
    }
    // Gửi yêu cầu lại khi vừa kết nối lại MQTT.
    void requestAgain() { if (active_) needRequest_ = true; }

    Result onChunk(uint32_t requestId, uint32_t index, uint32_t length)
    {
        if (!active_ || requestId != requestId_ || index != next_) return Result::Ignored;
        const uint32_t remaining = size_ - received_;
        const uint32_t expected = remaining < FW_CHUNK_SIZE ? remaining : FW_CHUNK_SIZE;
        if (length != expected) {
            active_ = false;
            return Result::Error;
        }
        received_ += length;
        ++next_;
        retry_ = 0;
        if (received_ == size_) {
            active_ = false;
            return Result::Complete;
        }
        needRequest_ = true;
        return Result::Accepted;
    }

private:
    bool active_ = false, needRequest_ = false;
    uint8_t retry_ = 0;
    uint32_t requestId_ = 0, size_ = 0, received_ = 0, next_ = 0, requestedAt_ = 0, retriesTotal_ = 0;
};

}  // namespace coreiot
