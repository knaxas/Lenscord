#pragma once
#include <cstdint>

namespace lenscord::proto {

constexpr uint16_t kDevicePort = 47800;
constexpr uint32_t kMaxPacketBytes = 64u * 1024u * 1024u;
constexpr int kProtocolVersion = 1;

enum class Type : uint16_t {
    Hello = 1,
    Start = 2,
    Stop = 3,
    Video = 4,
    KeyframeRequest = 5,
    Status = 6,
    Control = 7,
};

enum Flags : uint16_t {
    FlagKeyframe = 1,
};

#pragma pack(push, 1)
struct Header {
    uint32_t length;
    uint16_t type;
    uint16_t flags;
};
#pragma pack(pop)
static_assert(sizeof(Header) == 8, "header must be 8 bytes");

}
