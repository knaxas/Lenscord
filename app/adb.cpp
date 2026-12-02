#include "adb.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>

#include "net.h"

namespace lenscord::adb {
namespace {

constexpr uint16_t kAdbPort = 5037;

bool SendRequest(SOCKET s, const std::string& req) {
    char len[5];
    std::snprintf(len, sizeof(len), "%04x", static_cast<unsigned>(req.size()));
    return net::SendAll(s, len, 4) && net::SendAll(s, req.data(), req.size());
}

bool ReadStatus(SOCKET s) {
    char st[4];
    if (!net::RecvAll(s, st, 4)) return false;
    return std::memcmp(st, "OKAY", 4) == 0;
}

bool ReadLengthPrefixed(SOCKET s, std::string& out) {
    char len[5]{};
    if (!net::RecvAll(s, len, 4)) return false;
    unsigned n = std::strtoul(len, nullptr, 16);
    out.resize(n);
    return n == 0 || net::RecvAll(s, out.data(), n);
}

SOCKET ConnectServer() { return net::ConnectTcp("127.0.0.1", kAdbPort, 300); }

}

std::wstring FindAdbExe() {
    namespace fs = std::filesystem;
    std::vector<fs::path> candidates;

    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    fs::path dir = fs::path(exe).parent_path();
    candidates.push_back(dir / L"platform-tools" / L"adb.exe");
    candidates.push_back(dir / L"adb.exe");

    wchar_t buf[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"ANDROID_HOME", buf, MAX_PATH)) candidates.push_back(fs::path(buf) / L"platform-tools" / L"adb.exe");
    if (GetEnvironmentVariableW(L"ANDROID_SDK_ROOT", buf, MAX_PATH)) candidates.push_back(fs::path(buf) / L"platform-tools" / L"adb.exe");
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH))
        candidates.push_back(fs::path(buf) / L"Android" / L"Sdk" / L"platform-tools" / L"adb.exe");

    for (const auto& c : candidates) {
        std::error_code ec;
        if (fs::exists(c, ec)) return c.wstring();
    }
    wchar_t found[MAX_PATH]{};
    if (SearchPathW(nullptr, L"adb.exe", nullptr, MAX_PATH, found, nullptr)) return found;
    return {};
}

bool EnsureServer() {
    SOCKET s = ConnectServer();
    if (s != INVALID_SOCKET) {
        net::Close(s);
        return true;
    }
    static auto lastAttempt = std::chrono::steady_clock::time_point{};
    auto now = std::chrono::steady_clock::now();
    if (now - lastAttempt < std::chrono::seconds(10)) return false;
    lastAttempt = now;

    std::wstring adb = FindAdbExe();
    if (adb.empty()) return false;
    std::wstring cmd = L"\"" + adb + L"\" start-server";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    WaitForSingleObject(pi.hProcess, 8000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    s = ConnectServer();
    bool ok = s != INVALID_SOCKET;
    net::Close(s);
    return ok;
}

bool ListDevices(std::vector<Device>& out) {
    out.clear();
    SOCKET s = ConnectServer();
    if (s == INVALID_SOCKET) return false;
    net::SetRecvTimeout(s, 2000);
    std::string data;
    bool ok = SendRequest(s, "host:devices-l") && ReadStatus(s) && ReadLengthPrefixed(s, data);
    net::Close(s);
    if (!ok) return false;

    std::istringstream lines(data);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream words(line);
        Device d;
        if (!(words >> d.serial >> d.state)) continue;
        std::string w;
        while (words >> w) {
            if (w.rfind("model:", 0) == 0) {
                d.model = w.substr(6);
                for (char& c : d.model)
                    if (c == '_') c = ' ';
            }
        }
        out.push_back(d);
    }
    return true;
}

SOCKET Connect(const std::string& serial, uint16_t port) {
    SOCKET s = ConnectServer();
    if (s == INVALID_SOCKET) return s;
    net::SetRecvTimeout(s, 3000);
    if (!SendRequest(s, "host:transport:" + serial) || !ReadStatus(s) ||
        !SendRequest(s, "tcp:" + std::to_string(port)) || !ReadStatus(s)) {
        net::Close(s);
        return INVALID_SOCKET;
    }
    net::SetRecvTimeout(s, 0);
    BOOL noDelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    return s;
}

}
