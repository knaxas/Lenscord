#pragma once
#include <winsock2.h>

#include <cstdint>
#include <string>
#include <vector>

namespace lenscord::usbmux {

struct Device {
    int id = 0;
    std::string serial;
    std::string connection;
};

bool ServiceAvailable();
bool ListDevices(std::vector<Device>& out);
SOCKET Connect(int deviceId, uint16_t port);

}
