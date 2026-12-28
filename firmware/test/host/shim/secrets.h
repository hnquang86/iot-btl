#include "../../../../node_main/include/secrets.h.example"
// Cho phép mô phỏng nối cổng khác, ví dụ khi gateway và máy chủ thử chạy trên cùng một máy.
#undef COREIOT_PORT
#define COREIOT_PORT (std::getenv("SIM_PORT") ? std::atoi(std::getenv("SIM_PORT")) : 1883)
