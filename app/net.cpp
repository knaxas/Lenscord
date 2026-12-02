#include "net.h"

namespace lenscord::net {

bool Init() {
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

SOCKET ConnectTcp(const char* host, uint16_t port, int timeoutMs) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) return INVALID_SOCKET;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return s;

    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    int r = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (r == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
        fd_set wr, ex;
        FD_ZERO(&wr);
        FD_ZERO(&ex);
        FD_SET(s, &wr);
        FD_SET(s, &ex);
        timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
        r = select(0, nullptr, &wr, &ex, &tv);
        if (r <= 0 || FD_ISSET(s, &ex)) {
            closesocket(s);
            return INVALID_SOCKET;
        }
    } else if (r == SOCKET_ERROR) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    nonBlocking = 0;
    ioctlsocket(s, FIONBIO, &nonBlocking);

    BOOL noDelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    int buf = 8 * 1024 * 1024;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buf), sizeof(buf));
    return s;
}

bool SendAll(SOCKET s, const void* data, size_t len) {
    auto* p = static_cast<const char*>(data);
    while (len > 0) {
        int n = send(s, p, static_cast<int>(len > (1 << 20) ? (1 << 20) : len), 0);
        if (n <= 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

bool RecvAll(SOCKET s, void* data, size_t len) {
    auto* p = static_cast<char*>(data);
    while (len > 0) {
        int n = recv(s, p, static_cast<int>(len > (1 << 20) ? (1 << 20) : len), 0);
        if (n <= 0) return false;
        p += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

void SetRecvTimeout(SOCKET s, int ms) {
    DWORD t = static_cast<DWORD>(ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
}

void Close(SOCKET& s) {
    if (s != INVALID_SOCKET) {
        closesocket(s);
        s = INVALID_SOCKET;
    }
}

bool Connection::Read(Packet& p) {
    proto::Header h{};
    if (!RecvAll(sock_, &h, sizeof(h))) return false;
    if (h.length > proto::kMaxPacketBytes) return false;
    p.type = static_cast<proto::Type>(h.type);
    p.flags = h.flags;
    p.payload.resize(h.length);
    return h.length == 0 || RecvAll(sock_, p.payload.data(), h.length);
}

bool Connection::Write(proto::Type type, uint16_t flags, const void* data, size_t len) {
    proto::Header h{static_cast<uint32_t>(len), static_cast<uint16_t>(type), flags};
    std::lock_guard g(writeLock_);
    if (sock_ == INVALID_SOCKET) return false;
    return SendAll(sock_, &h, sizeof(h)) && (len == 0 || SendAll(sock_, data, len));
}

void Connection::Shutdown() {
    if (sock_ != INVALID_SOCKET) shutdown(sock_, SD_BOTH);
}

void Connection::Close() {
    std::lock_guard g(writeLock_);
    net::Close(sock_);
}

}
