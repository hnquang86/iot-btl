// Kiểm thử phần giao thức trên máy tính, không cần mạch.
// g++ -std=c++17 -I../shared test_protocol.cpp -o test_protocol && ./test_protocol
#include <cstdio>
#include <vector>

#include "coreiot_protocol.h"
#include "espnow_protocol.h"

static int failures = 0, checks = 0;
#define CHECK(condition) \
    do { ++checks; if (!(condition)) { ++failures; std::printf("SAI dong %d: %s\n", __LINE__, #condition); } } while (0)

static void testEspNow()
{
    using namespace espnow_proto;
    CHECK(crc16(reinterpret_cast<const uint8_t *>("123456789"), 9) == 0x29B1);  // giá trị chuẩn CCITT-FALSE
    CHECK(sizeof(SensorPacket) <= 250 && sizeof(AckPacket) <= 250);             // giới hạn ESP-NOW

    SensorPacket packet = {}, out = {};
    packet.nodeId = 0xAABBCCDD;
    packet.seq = 7;
    set_reading(packet, 31.26f, 74.81f, true);
    seal(packet, TYPE_SENSOR);
    std::vector<uint8_t> raw(sizeof(packet));
    std::memcpy(raw.data(), &packet, sizeof(packet));
    CHECK(parse(raw.data(), raw.size(), TYPE_SENSOR, out));
    CHECK(out.tempCenti == 3126 && out.humiCenti == 7481 && (out.flags & SENSOR_FLAG_VALID));
    CHECK(!parse(raw.data(), raw.size() - 1, TYPE_SENSOR, out));
    CHECK(!parse(raw.data(), raw.size(), TYPE_ACK, out));
    for (size_t i = 0; i < raw.size(); ++i) {  // lỗi 1 bit ở bất kỳ byte nào đều bị phát hiện
        raw[i] ^= 0x10;
        CHECK(!parse(raw.data(), raw.size(), TYPE_SENSOR, out));
        raw[i] ^= 0x10;
    }
    set_reading(packet, NAN, 50.0f, true);
    CHECK(!(packet.flags & SENSOR_FLAG_VALID));
    set_reading(packet, -12.34f, 50.0f, true);
    CHECK(packet.tempCenti == -1234);
    set_reading(packet, 25.0f, 101.0f, true);
    CHECK(!(packet.flags & SENSOR_FLAG_VALID));

    LinkStats stats;
    CHECK(stats.accept(1, 10));
    CHECK(!stats.accept(1, 10));  // gửi lại
    CHECK(stats.accept(1, 11));
    CHECK(stats.accept(1, 14));   // mất 12 và 13
    CHECK(!stats.accept(1, 12));  // gói cũ đến muộn
    CHECK(stats.received() == 3 && stats.lost() == 2 && stats.duplicates() == 2);
    CHECK(std::fabs(stats.lossPercent() - 40.0f) < 0.001f);
    CHECK(stats.accept(2, 1));    // node khởi động lại: không tính là mất gói
    CHECK(stats.lost() == 2);
}

static void testCoreIot()
{
    using namespace coreiot;
    uint32_t id, chunk;
    CHECK(parse_fw_topic("v2/fw/response/3/chunk/128", id, chunk) && id == 3 && chunk == 128);
    CHECK(!parse_fw_topic("v2/fw/response/3/chunk/", id, chunk));
    CHECK(!parse_fw_topic("v2/fw/response/x/chunk/1", id, chunk));
    CHECK(!parse_fw_topic("v1/devices/me/attributes", id, chunk));
    CHECK(is_sha256_hex(std::string(64, 'a')) && !is_sha256_hex(std::string(63, 'a')) && !is_sha256_hex(std::string(64, 'g')));

    FwDownload fw;
    bool failed;
    CHECK(!fw.begin(1, 0));
    CHECK(fw.begin(1, 2 * FW_CHUNK_SIZE + 10));
    CHECK(fw.poll(1000, failed) && fw.nextChunk() == 0);
    CHECK(!fw.poll(1001, failed));  // đang chờ trả lời
    CHECK(fw.onChunk(9, 0, FW_CHUNK_SIZE) == FwDownload::Result::Ignored);
    CHECK(fw.onChunk(1, 1, FW_CHUNK_SIZE) == FwDownload::Result::Ignored);
    CHECK(fw.onChunk(1, 0, FW_CHUNK_SIZE) == FwDownload::Result::Accepted);
    CHECK(fw.onChunk(1, 0, FW_CHUNK_SIZE) == FwDownload::Result::Ignored);  // chunk lặp không ghi hai lần
    CHECK(!fw.poll(1100, failed));  // giãn cách để không vượt giới hạn tần suất của server
    CHECK(fw.poll(1150, failed) && fw.nextChunk() == 1);
    CHECK(fw.poll(1150 + FwDownload::TIMEOUT_MS, failed) && fw.retries() == 1);
    CHECK(fw.onChunk(1, 1, FW_CHUNK_SIZE) == FwDownload::Result::Accepted);
    CHECK(fw.onChunk(1, 2, 10) == FwDownload::Result::Complete && fw.percent() == 100 && !fw.active());

    CHECK(fw.begin(2, 100));
    CHECK(fw.onChunk(2, 0, 99) == FwDownload::Result::Error && !fw.active());

    CHECK(fw.begin(3, 100));
    uint32_t now = 0;
    int requests = 0;
    for (; !failed && requests < 100; now += FwDownload::TIMEOUT_MS) requests += fw.poll(now, failed);
    CHECK(failed && requests == 1 + FwDownload::MAX_RETRIES && !fw.active());

    CHECK(fw.begin(4, 100));
    CHECK(fw.poll(0xFFFFFFF0U, failed));       // bộ đếm millis() tràn số
    CHECK(!fw.poll(0x10U, failed) && !failed);
}

int main()
{
    testEspNow();
    testCoreIot();
    std::printf("%d kiem tra, %d loi\n", checks, failures);
    return failures != 0;
}
