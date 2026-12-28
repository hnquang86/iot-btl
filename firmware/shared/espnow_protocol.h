// Giao thức ESP-NOW dùng chung cho node cảm biến và node trung tâm (T06).
// Header thuần C++ để có thể kiểm thử trên máy tính.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace espnow_proto {

constexpr uint16_t MAGIC = 0x4E45;  // "EN"
constexpr uint8_t VERSION = 1;
constexpr uint8_t TYPE_SENSOR = 1;
constexpr uint8_t TYPE_ACK = 2;

constexpr uint8_t SENSOR_FLAG_VALID = 0x01;
constexpr uint8_t ACK_FLAG_FAN_ON = 0x01;
constexpr uint8_t ACK_FLAG_CLOUD = 0x02;       // node trung tâm đang nối CoreIOT
constexpr uint8_t ACK_FLAG_CLOUD_VENT = 0x04;  // server yêu cầu thông gió

struct __attribute__((packed)) SensorPacket {
    uint16_t magic;
    uint8_t version;
    uint8_t type;
    uint32_t nodeId;
    uint32_t bootId;
    uint32_t seq;        // tăng 1 sau mỗi mẫu; gửi lại giữ nguyên seq
    uint32_t uptimeMs;
    int16_t tempCenti;   // nhiệt độ x100
    uint16_t humiCenti;  // độ ẩm x100
    uint8_t flags;
    uint8_t attempt;     // lần gửi thứ mấy của mẫu này (từ 1)
    uint32_t txTotal;    // tổng số lần phát, không tính lúc dò kênh
    uint32_t ackTotal;   // tổng số ACK nhận được
    uint32_t lastRttUs;  // thời gian khứ hồi của lần gửi thành công gần nhất
    uint16_t crc;
};

struct __attribute__((packed)) AckPacket {
    uint16_t magic;
    uint8_t version;
    uint8_t type;
    uint32_t nodeId;  // node được xác nhận
    uint32_t seq;
    uint8_t flags;
    uint8_t risk;     // 1 bình thường, 2 cảnh báo, 3 nguy hiểm
    uint16_t crc;
};

// CRC-16/CCITT-FALSE
inline uint16_t crc16(const uint8_t *data, size_t length)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < length; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
    }
    return crc;
}

template <typename Packet>
inline void seal(Packet &packet, uint8_t type)
{
    packet.magic = MAGIC;
    packet.version = VERSION;
    packet.type = type;
    packet.crc = crc16(reinterpret_cast<const uint8_t *>(&packet), sizeof(Packet) - sizeof(uint16_t));
}

template <typename Packet>
inline bool parse(const uint8_t *data, size_t length, uint8_t type, Packet &out)
{
    if (data == nullptr || length != sizeof(Packet)) return false;
    std::memcpy(&out, data, sizeof(Packet));
    return out.magic == MAGIC && out.version == VERSION && out.type == type
        && out.crc == crc16(data, sizeof(Packet) - sizeof(uint16_t));
}

inline void set_reading(SensorPacket &packet, float temperature, float humidity, bool valid)
{
    valid = valid && std::isfinite(temperature) && std::isfinite(humidity)
        && temperature >= -40.0f && temperature <= 80.0f && humidity >= 0.0f && humidity <= 100.0f;
    packet.flags = valid ? SENSOR_FLAG_VALID : 0;
    packet.tempCenti = valid ? static_cast<int16_t>(std::lround(temperature * 100.0f)) : 0;
    packet.humiCenti = valid ? static_cast<uint16_t>(std::lround(humidity * 100.0f)) : 0;
}

// Thống kê đường truyền phía nhận: phát hiện gói trùng và gói mất theo seq.
class LinkStats {
public:
    // Trả về true nếu là mẫu mới, false nếu là gói lặp hoặc gói cũ.
    bool accept(uint32_t bootId, uint32_t seq)
    {
        if (!started_ || bootId != bootId_) {
            started_ = true;
            bootId_ = bootId;
            lastSeq_ = seq;
            ++received_;
            return true;
        }
        const uint32_t step = seq - lastSeq_;
        if (step == 0 || step > 0x80000000U) {
            ++duplicates_;
            return false;
        }
        lost_ += step - 1;
        lastSeq_ = seq;
        ++received_;
        return true;
    }
    uint32_t received() const { return received_; }
    uint32_t lost() const { return lost_; }
    uint32_t duplicates() const { return duplicates_; }
    float lossPercent() const
    {
        const uint32_t total = received_ + lost_;
        return total ? 100.0f * lost_ / total : 0.0f;
    }

private:
    bool started_ = false;
    uint32_t bootId_ = 0, lastSeq_ = 0, received_ = 0, lost_ = 0, duplicates_ = 0;
};

}  // namespace espnow_proto
