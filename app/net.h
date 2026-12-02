#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "protocol.h"

namespace lenscord::net {

bool Init();
SOCKET ConnectTcp(const char* host, uint16_t port, int timeoutMs);
bool SendAll(SOCKET s, const void* data, size_t len);
bool RecvAll(SOCKET s, void* data, size_t len);
void SetRecvTimeout(SOCKET s, int ms);
void Close(SOCKET& s);

struct Packet {
    proto::Type type{};
    uint16_t flags = 0;
    std::vector<uint8_t> payload;
};

class Connection {
public:
    explicit Connection(SOCKET s) : sock_(s) {}
    ~Connection() { Close(); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    bool Read(Packet& p);
    bool Write(proto::Type type, uint16_t flags, const void* data, size_t len);
    bool WriteJson(proto::Type type, const std::string& json) { return Write(type, 0, json.data(), json.size()); }
    void Shutdown();
    void Close();
    SOCKET Socket() const { return sock_; }

private:
    SOCKET sock_;
    std::mutex writeLock_;
};

}
