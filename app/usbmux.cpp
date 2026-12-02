#include "usbmux.h"

#include <set>

#include "net.h"

namespace lenscord::usbmux {
namespace {

constexpr uint16_t kUsbmuxPort = 27015;
constexpr uint32_t kPlistMessage = 8;

#pragma pack(push, 1)
struct MuxHeader {
    uint32_t length;
    uint32_t version;
    uint32_t message;
    uint32_t tag;
};
#pragma pack(pop)

std::string MakePlist(const std::string& body) {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
           "<plist version=\"1.0\"><dict>"
           "<key>ClientVersionString</key><string>lenscord-1.0</string>"
           "<key>ProgName</key><string>Lenscord</string>"
           "<key>kLibUSBMuxVersion</key><integer>3</integer>" +
           body + "</dict></plist>";
}

bool SendPlist(SOCKET s, const std::string& xml, uint32_t tag) {
    MuxHeader h{static_cast<uint32_t>(sizeof(MuxHeader) + xml.size()), 1, kPlistMessage, tag};
    return net::SendAll(s, &h, sizeof(h)) && net::SendAll(s, xml.data(), xml.size());
}

bool RecvPlist(SOCKET s, std::string& xml) {
    MuxHeader h{};
    if (!net::RecvAll(s, &h, sizeof(h))) return false;
    if (h.length < sizeof(h) || h.length > 4 * 1024 * 1024) return false;
    xml.resize(h.length - sizeof(h));
    return xml.empty() || net::RecvAll(s, xml.data(), xml.size());
}

std::string Compact(const std::string& xml) {
    std::string out;
    out.reserve(xml.size());
    bool betweenTags = false;
    for (char c : xml) {
        if (c == '>') {
            betweenTags = true;
            out.push_back(c);
            continue;
        }
        if (betweenTags && (c == ' ' || c == '\n' || c == '\r' || c == '\t')) continue;
        betweenTags = false;
        out.push_back(c);
    }
    return out;
}

std::string Value(const std::string& xml, const std::string& key, size_t from = 0, size_t to = std::string::npos) {
    const std::string k = "<key>" + key + "</key>";
    size_t p = xml.find(k, from);
    if (p == std::string::npos || (to != std::string::npos && p >= to)) return {};
    p += k.size();
    size_t open = xml.find('>', p);
    if (open == std::string::npos) return {};
    size_t close = xml.find('<', open + 1);
    if (close == std::string::npos) return {};
    return xml.substr(open + 1, close - open - 1);
}

}

bool ServiceAvailable() {
    SOCKET s = net::ConnectTcp("127.0.0.1", kUsbmuxPort, 300);
    bool ok = s != INVALID_SOCKET;
    net::Close(s);
    return ok;
}

bool ListDevices(std::vector<Device>& out) {
    out.clear();
    SOCKET s = net::ConnectTcp("127.0.0.1", kUsbmuxPort, 500);
    if (s == INVALID_SOCKET) return false;
    net::SetRecvTimeout(s, 2000);
    std::string xml;
    bool ok = SendPlist(s, MakePlist("<key>MessageType</key><string>ListDevices</string>"), 1) && RecvPlist(s, xml);
    net::Close(s);
    if (!ok) return false;

    xml = Compact(xml);
    const std::string marker = "<string>Attached</string>";
    std::set<int> seen;
    size_t pos = xml.find(marker);
    while (pos != std::string::npos) {
        size_t next = xml.find(marker, pos + marker.size());
        Device d;
        std::string id = Value(xml, "DeviceID", pos, next);
        if (id.empty()) {
            size_t dictStart = xml.rfind("<dict>", pos);
            id = Value(xml, "DeviceID", dictStart == std::string::npos ? 0 : dictStart, next);
        }
        d.id = id.empty() ? 0 : std::atoi(id.c_str());
        d.serial = Value(xml, "SerialNumber", pos, next);
        d.connection = Value(xml, "ConnectionType", pos, next);
        if (d.id > 0 && seen.insert(d.id).second) out.push_back(d);
        pos = next;
    }
    return true;
}

SOCKET Connect(int deviceId, uint16_t port) {
    SOCKET s = net::ConnectTcp("127.0.0.1", kUsbmuxPort, 500);
    if (s == INVALID_SOCKET) return s;
    net::SetRecvTimeout(s, 3000);
    const uint16_t swapped = static_cast<uint16_t>(((port & 0xFF) << 8) | (port >> 8));
    const std::string body = "<key>MessageType</key><string>Connect</string>"
                             "<key>DeviceID</key><integer>" + std::to_string(deviceId) + "</integer>"
                             "<key>PortNumber</key><integer>" + std::to_string(swapped) + "</integer>";
    std::string xml;
    if (!SendPlist(s, MakePlist(body), 2) || !RecvPlist(s, xml)) {
        net::Close(s);
        return INVALID_SOCKET;
    }
    xml = Compact(xml);
    if (Value(xml, "Number") != "0") {
        net::Close(s);
        return INVALID_SOCKET;
    }
    net::SetRecvTimeout(s, 0);
    return s;
}

}
