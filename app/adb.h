#pragma once
#include <winsock2.h>

#include <cstdint>
#include <string>
#include <vector>

namespace lenscord::adb {

struct Device {
    std::string serial;
    std::string state;
    std::string model;
};

std::wstring FindAdbExe();
bool EnsureServer();
bool ListDevices(std::vector<Device>& out);
SOCKET Connect(const std::string& serial, uint16_t port);

}
