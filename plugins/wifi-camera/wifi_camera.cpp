#define SECURITY_WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <ncrypt.h>
#include <schannel.h>
#include <security.h>
#include <wincodec.h>
#include <wincrypt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "lenscord_plugin.h"
#include "certs.h"
#include "qrcodegen.hpp"

namespace {

enum ParamIndex { kLink, kPort, kShowIdle, kParamCount };

const LcParam kParams[kParamCount] = {
    {"link", "Adresse fürs Handy", "Mit der Handykamera scannen oder im Browser des Handys öffnen. Handy und PC müssen im gleichen WLAN sein.",
     LC_PARAM_LINK, 0, 0, 0, nullptr, nullptr, 0},
    {"port", "Port", "Netzwerk-Port der Webseite. Nur ändern, wenn 47900 schon belegt ist.", LC_PARAM_INT, 1024, 65535, 47900,
     "%d", nullptr, 0},
    {"show_idle", "Anleitung mit QR-Code anzeigen", "Zeigt eine Anleitung mit QR-Code als Kamerabild, solange kein Handy verbunden ist.",
     LC_PARAM_BOOL, 0, 1, 1, nullptr, nullptr, 0},
};


uint8_t C8(float v) { return static_cast<uint8_t>(std::clamp(v + 0.5f, 0.0f, 255.0f)); }

void BgraToNv12(const uint8_t* bgra, int stride, int w, int h, std::vector<uint8_t>& nv) {
    nv.resize(static_cast<size_t>(w) * h * 3 / 2);
    uint8_t* uvBase = nv.data() + static_cast<size_t>(w) * h;
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = bgra + static_cast<size_t>(y) * stride;
        uint8_t* out = nv.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            const float b = row[x * 4] / 255.0f, g = row[x * 4 + 1] / 255.0f, r = row[x * 4 + 2] / 255.0f;
            const float yy = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            out[x] = C8(16 + 219 * yy);
            if (!(x & 1) && !(y & 1)) {
                uint8_t* c = uvBase + static_cast<size_t>(y / 2) * w + x;
                c[0] = C8(128 + 224 * (b - yy) / 1.8556f);
                c[1] = C8(128 + 224 * (r - yy) / 1.5748f);
            }
        }
    }
}

std::string Base64(const uint8_t* data, DWORD size) {
    DWORD len = 0;
    CryptBinaryToStringA(data, size, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &len);
    std::string out(len, '\0');
    CryptBinaryToStringA(data, size, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out.data(), &len);
    out.resize(len);
    return out;
}

std::string Sha1Base64(const std::string& text) {
    uint8_t digest[20]{};
    BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(text.data())),
               static_cast<ULONG>(text.size()), digest, sizeof(digest));
    return Base64(digest, sizeof(digest));
}

class TlsConnection {
public:
    TlsConnection(SOCKET s, CredHandle* cred) : s_(s), cred_(cred) {}
    ~TlsConnection() {
        if (hasContext_) DeleteSecurityContext(&ctx_);
    }

    bool Handshake() {
        bool first = true, needRead = true;
        while (true) {
            if (needRead && !ReadMore()) return false;
            needRead = false;
            SecBuffer inBufs[2] = {{static_cast<unsigned long>(in_.size()), SECBUFFER_TOKEN, in_.data()}, {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc inDesc{SECBUFFER_VERSION, 2, inBufs};
            SecBuffer outBufs[1] = {{0, SECBUFFER_TOKEN, nullptr}};
            SecBufferDesc outDesc{SECBUFFER_VERSION, 1, outBufs};
            ULONG attrs = 0;
            const ULONG flags = ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | ASC_REQ_CONFIDENTIALITY |
                                ASC_REQ_EXTENDED_ERROR | ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM;
            SECURITY_STATUS st = AcceptSecurityContext(cred_, first ? nullptr : &ctx_, &inDesc, flags, 0, first ? &ctx_ : nullptr,
                                                       &outDesc, &attrs, nullptr);
            if (st == SEC_E_INCOMPLETE_MESSAGE) {
                needRead = true;
                continue;
            }
            if (first && (st == SEC_E_OK || st == SEC_I_CONTINUE_NEEDED || outBufs[0].pvBuffer)) {
                first = false;
                hasContext_ = true;
            }
            if (outBufs[0].pvBuffer) {
                const bool ok = SendRaw(outBufs[0].pvBuffer, outBufs[0].cbBuffer);
                FreeContextBuffer(outBufs[0].pvBuffer);
                if (!ok) return false;
            }
            if (st != SEC_E_OK && st != SEC_I_CONTINUE_NEEDED) return false;
            if (inBufs[1].BufferType == SECBUFFER_EXTRA && inBufs[1].cbBuffer > 0)
                in_.erase(in_.begin(), in_.end() - inBufs[1].cbBuffer);
            else
                in_.clear();
            if (st == SEC_E_OK) break;
            needRead = in_.empty();
        }
        return QueryContextAttributes(&ctx_, SECPKG_ATTR_STREAM_SIZES, &sizes_) == SEC_E_OK;
    }

    bool ReadExact(void* dst, size_t n) {
        auto* out = static_cast<uint8_t*>(dst);
        while (n > 0) {
            if (plain_.empty() && !Decrypt()) return false;
            const size_t take = std::min(n, plain_.size());
            std::memcpy(out, plain_.data(), take);
            plain_.erase(plain_.begin(), plain_.begin() + take);
            out += take;
            n -= take;
        }
        return true;
    }

    bool ReadUntil(const std::string& marker, std::string& out, size_t limit) {
        while (true) {
            auto it = std::search(plain_.begin(), plain_.end(), marker.begin(), marker.end());
            if (it != plain_.end()) {
                out.assign(plain_.begin(), it + marker.size());
                plain_.erase(plain_.begin(), it + marker.size());
                return true;
            }
            if (plain_.size() > limit || !Decrypt()) return false;
        }
    }

    bool Send(const void* data, size_t size) {
        std::lock_guard g(sendLock_);
        const auto* p = static_cast<const uint8_t*>(data);
        std::vector<char> buf;
        while (size > 0) {
            const size_t chunk = std::min<size_t>(size, sizes_.cbMaximumMessage);
            buf.assign(sizes_.cbHeader + chunk + sizes_.cbTrailer, 0);
            std::memcpy(buf.data() + sizes_.cbHeader, p, chunk);
            SecBuffer b[4] = {{sizes_.cbHeader, SECBUFFER_STREAM_HEADER, buf.data()},
                              {static_cast<unsigned long>(chunk), SECBUFFER_DATA, buf.data() + sizes_.cbHeader},
                              {sizes_.cbTrailer, SECBUFFER_STREAM_TRAILER, buf.data() + sizes_.cbHeader + chunk},
                              {0, SECBUFFER_EMPTY, nullptr}};
            SecBufferDesc desc{SECBUFFER_VERSION, 4, b};
            if (EncryptMessage(&ctx_, 0, &desc, 0) != SEC_E_OK) return false;
            if (!SendRaw(buf.data(), b[0].cbBuffer + b[1].cbBuffer + b[2].cbBuffer)) return false;
            p += chunk;
            size -= chunk;
        }
        return true;
    }

private:
    bool ReadMore() {
        char tmp[16384];
        const int n = recv(s_, tmp, sizeof(tmp), 0);
        if (n <= 0) return false;
        in_.insert(in_.end(), tmp, tmp + n);
        return true;
    }

    bool SendRaw(const void* data, size_t size) {
        const auto* p = static_cast<const char*>(data);
        while (size > 0) {
            const int n = send(s_, p, static_cast<int>(std::min<size_t>(size, 1 << 20)), 0);
            if (n <= 0) return false;
            p += n;
            size -= n;
        }
        return true;
    }

    bool Decrypt() {
        while (true) {
            if (!in_.empty()) {
                SecBuffer b[4] = {{static_cast<unsigned long>(in_.size()), SECBUFFER_DATA, in_.data()},
                                  {0, SECBUFFER_EMPTY, nullptr},
                                  {0, SECBUFFER_EMPTY, nullptr},
                                  {0, SECBUFFER_EMPTY, nullptr}};
                SecBufferDesc desc{SECBUFFER_VERSION, 4, b};
                const SECURITY_STATUS st = DecryptMessage(&ctx_, &desc, 0, nullptr);
                if (st == SEC_E_OK) {
                    std::vector<char> extra;
                    bool gotData = false;
                    for (auto& buf : b) {
                        if (buf.BufferType == SECBUFFER_DATA && buf.cbBuffer) {
                            const char* d = static_cast<const char*>(buf.pvBuffer);
                            plain_.insert(plain_.end(), d, d + buf.cbBuffer);
                            gotData = true;
                        } else if (buf.BufferType == SECBUFFER_EXTRA && buf.cbBuffer) {
                            const char* d = static_cast<const char*>(buf.pvBuffer);
                            extra.assign(d, d + buf.cbBuffer);
                        }
                    }
                    in_ = std::move(extra);
                    if (gotData) return true;
                    continue;
                }
                if (st != SEC_E_INCOMPLETE_MESSAGE) return false;
            }
            if (!ReadMore()) return false;
        }
    }

    SOCKET s_;
    CredHandle* cred_;
    CtxtHandle ctx_{};
    bool hasContext_ = false;
    SecPkgContext_StreamSizes sizes_{};
    std::vector<char> in_;
    std::vector<char> plain_;
    std::mutex sendLock_;
};

std::string LocalAddress() {
    ULONG size = 16384;
    std::vector<uint8_t> buf(size);
    auto* list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_DNS_SERVER, nullptr, list, &size) == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        if (GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_DNS_SERVER, nullptr, list, &size) != NO_ERROR)
            return {};
    }
    std::string fallback;
    for (auto* a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            char ip[INET_ADDRSTRLEN]{};
            inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr, ip, sizeof(ip));
            const std::string s = ip;
            if (s.rfind("169.254.", 0) == 0) continue;
            if (a->FirstGatewayAddress && (a->IfType == IF_TYPE_IEEE80211 || a->IfType == IF_TYPE_ETHERNET_CSMACD)) return s;
            if (fallback.empty()) fallback = s;
        }
    }
    return fallback;
}

std::string LoadPage() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&LoadPage), &self);
    HRSRC res = FindResourceW(self, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(10));
    if (!res) return "<h1>Lenscord</h1>";
    HGLOBAL data = LoadResource(self, res);
    return std::string(static_cast<const char*>(LockResource(data)), SizeofResource(self, res));
}

class WifiCamera {
public:
    explicit WifiCamera(const LcHost* host) : host_(*host) {
        for (int i = 0; i < kParamCount; ++i) params_[i] = kParams[i].default_value;
        page_ = LoadPage();
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
    }

    ~WifiCamera() {
        StopServer();
        if (wic_) wic_->Release();
        ReleaseCredentials();
        WSACleanup();
    }

    void SetParam(const char* id, float value) {
        for (int i = 0; i < kParamCount; ++i)
            if (std::strcmp(kParams[i].id, id) == 0) params_[i] = value;
    }

    int32_t Process(LcFrame*) {
        EnsureServer();
        return 0;
    }

    const char* Status() {
        std::lock_guard g(lock_);
        statusCopy_ = status_;
        return statusCopy_.c_str();
    }

    int32_t SourceSize(int32_t* w, int32_t* h) {
        EnsureServer();
        std::lock_guard g(lock_);
        const auto now = std::chrono::steady_clock::now();
        if (frameW_ > 0 && now - frameTime_ < std::chrono::seconds(2)) {
            *w = frameW_;
            *h = frameH_;
            return 2;
        }
        if (params_[kShowIdle] >= 0.5f && !idle_.empty()) {
            *w = kIdleW;
            *h = kIdleH;
            return 1;
        }
        return 0;
    }

    int32_t SourceRead(LcFrame* f) {
        std::lock_guard g(lock_);
        const auto now = std::chrono::steady_clock::now();
        if (frameW_ > 0 && now - frameTime_ < std::chrono::seconds(2)) {
            if (f->width != frameW_ || f->height != frameH_ || deliveredSeq_ == frameSeq_) return 0;
            CopyNv12(frame_, frameW_, frameH_, f);
            deliveredSeq_ = frameSeq_;
            return 1;
        }
        if (idle_.empty() || f->width != kIdleW || f->height != kIdleH) return 0;
        if (now - lastIdle_ < std::chrono::milliseconds(200)) return 0;
        lastIdle_ = now;
        CopyNv12(idle_, kIdleW, kIdleH, f);
        return 1;
    }

    const char* GetText(const char* id) {
        std::lock_guard g(serverLock_);
        textCopy_ = std::strcmp(id, "link") == 0 && running_ ? Url() : std::string();
        return textCopy_.c_str();
    }

private:
    static constexpr int kIdleW = 1280, kIdleH = 720;

    static void CopyNv12(const std::vector<uint8_t>& src, int w, int h, LcFrame* f) {
        for (int y = 0; y < h; ++y) std::memcpy(f->y + static_cast<size_t>(y) * f->y_stride, src.data() + static_cast<size_t>(y) * w, w);
        const uint8_t* uv = src.data() + static_cast<size_t>(w) * h;
        for (int y = 0; y < h / 2; ++y) std::memcpy(f->uv + static_cast<size_t>(y) * f->uv_stride, uv + static_cast<size_t>(y) * w, w);
    }


    void ReleaseCredentials() {
        if (hasCred_) FreeCredentialsHandle(&cred_);
        hasCred_ = false;
        certs_.Release();
    }

    bool PrepareCredentials() {
        ReleaseCredentials();
        ips_ = certs::LocalIPv4();
        certs_ = certs::Ensure(ips_);
        if (!certs_.leaf) {
            SetStatus(certs_.error);
            return false;
        }
        SCHANNEL_CRED sc{};
        sc.dwVersion = SCHANNEL_CRED_VERSION;
        sc.cCreds = 1;
        sc.paCred = &certs_.leaf;
        sc.grbitEnabledProtocols = SP_PROT_TLS1_2_SERVER;
        sc.dwFlags = SCH_USE_STRONG_CRYPTO;
        TimeStamp expiry;
        if (AcquireCredentialsHandleW(nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_INBOUND, nullptr, &sc, nullptr, nullptr, &cred_,
                                      &expiry) != SEC_E_OK) {
            SetStatus("Verschlüsselung konnte nicht gestartet werden");
            certs_.Release();
            return false;
        }
        hasCred_ = true;
        return true;
    }

    void SetStatus(const std::string& s) {
        std::lock_guard g(lock_);
        status_ = s;
    }

    void EnsureServer() {
        std::lock_guard serverGuard(serverLock_);
        const int port = static_cast<int>(params_[kPort] + 0.5f);
        const auto now = std::chrono::steady_clock::now();
        if (port == port_ && running_) {
            if (now - lastAddressCheck_ > std::chrono::seconds(5)) {
                lastAddressCheck_ = now;
                const auto ips = certs::LocalIPv4();
                const std::string addr = LocalAddress();
                if (ips != ips_ && !connected_) {
                    StopServer();
                    return;
                }
                if (addr != address_) {
                    address_ = addr;
                    BuildIdle();
                    if (!connected_) SetStatus(ReadyText());
                }
            }
            return;
        }
        if (now < nextStart_) return;
        StopServer();
        if (!PrepareCredentials()) {
            nextStart_ = now + std::chrono::seconds(5);
            return;
        }
        port_ = port;
        listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        BOOL excl = TRUE;
        setsockopt(listen_, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof(excl));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(port));
        addr.sin_addr.s_addr = INADDR_ANY;
        if (bind(listen_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 || listen(listen_, 8) != 0) {
            closesocket(listen_);
            listen_ = INVALID_SOCKET;
            SetStatus("Port " + std::to_string(port) + " ist belegt, bitte einen anderen wählen");
            nextStart_ = now + std::chrono::seconds(3);
            return;
        }
        quit_ = false;
        running_ = true;
        address_ = LocalAddress();
        lastAddressCheck_ = now;
        BuildIdle();
        SetStatus(ReadyText());
        acceptThread_ = std::thread([this] { AcceptLoop(); });
    }

    std::string Url() const { return "https://" + (address_.empty() ? std::string("<PC-IP>") : address_) + ":" + std::to_string(port_); }
    std::string ReadyText() const { return "Bereit: " + Url() + " auf dem Handy öffnen"; }

    void StopServer() {
        quit_ = true;
        if (listen_ != INVALID_SOCKET) closesocket(listen_);
        listen_ = INVALID_SOCKET;
        if (acceptThread_.joinable()) acceptThread_.join();
        {
            std::lock_guard g(clientsLock_);
            for (SOCKET s : clients_) shutdown(s, SD_BOTH);
        }
        for (auto& w : workers_)
            if (w.thread.joinable()) w.thread.join();
        workers_.clear();
        running_ = false;
    }

    void AcceptLoop() {
        while (!quit_) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(listen_, &set);
            timeval tv{0, 200000};
            if (select(0, &set, nullptr, nullptr, &tv) <= 0) continue;
            SOCKET s = accept(listen_, nullptr, nullptr);
            if (s == INVALID_SOCKET) continue;
            BOOL noDelay = TRUE;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
            {
                std::lock_guard g(clientsLock_);
                clients_.push_back(s);
            }
            for (auto it = workers_.begin(); it != workers_.end();) {
                if (*it->done) {
                    it->thread.join();
                    it = workers_.erase(it);
                } else {
                    ++it;
                }
            }
            auto done = std::make_shared<std::atomic<bool>>(false);
            workers_.push_back({std::thread([this, s, done] {
                                    Serve(s);
                                    *done = true;
                                }),
                                done});
        }
    }

    void Serve(SOCKET s) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DWORD timeout = 15000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        {
            TlsConnection tls(s, &cred_);
            std::string head;
            if (tls.Handshake() && tls.ReadUntil("\r\n\r\n", head, 16384)) HandleRequest(tls, s, head);
        }
        {
            std::lock_guard g(clientsLock_);
            clients_.erase(std::remove(clients_.begin(), clients_.end(), s), clients_.end());
        }
        closesocket(s);
        CoUninitialize();
    }

    void HandleRequest(TlsConnection& tls, SOCKET s, const std::string& head) {
        const size_t sp1 = head.find(' '), sp2 = head.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) return;
        const std::string path = head.substr(sp1 + 1, sp2 - sp1 - 1);
        std::map<std::string, std::string> headers;
        size_t pos = head.find("\r\n") + 2;
        while (pos < head.size()) {
            const size_t end = head.find("\r\n", pos);
            if (end == std::string::npos || end == pos) break;
            const std::string line = head.substr(pos, end - pos);
            const size_t colon = line.find(':');
            if (colon != std::string::npos) {
                std::string key = line.substr(0, colon);
                std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                size_t v = colon + 1;
                while (v < line.size() && line[v] == ' ') ++v;
                headers[key] = line.substr(v);
            }
            pos = end + 2;
        }
        if (path == "/ws" && headers.count("sec-websocket-key")) {
            const std::string accept = Sha1Base64(headers["sec-websocket-key"] + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
            const std::string resp = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                                     accept + "\r\n\r\n";
            if (!tls.Send(resp.data(), resp.size())) return;
            DWORD timeout = 0;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            WebSocketLoop(tls);
            return;
        }
        if (path == "/lenscord-ca.crt" && certs_.ca) {
            const std::string body(reinterpret_cast<const char*>(certs_.ca->pbCertEncoded), certs_.ca->cbCertEncoded);
            const std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: application/x-x509-ca-cert\r\nContent-Disposition: attachment; filename=\"lenscord-ca.crt\"\r\nContent-Length: " +
                                     std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            tls.Send(resp.data(), resp.size());
            return;
        }
        if (path == "/" || path.rfind("/?", 0) == 0) {
            const std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\nContent-Length: " +
                                     std::to_string(page_.size()) + "\r\nConnection: close\r\n\r\n" + page_;
            tls.Send(resp.data(), resp.size());
            return;
        }
        const std::string resp = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        tls.Send(resp.data(), resp.size());
    }

    void SendWs(TlsConnection& tls, uint8_t opcode, const void* data, size_t size) {
        std::vector<uint8_t> f;
        f.push_back(0x80 | opcode);
        if (size < 126) {
            f.push_back(static_cast<uint8_t>(size));
        } else if (size < 65536) {
            f.push_back(126);
            f.push_back(static_cast<uint8_t>(size >> 8));
            f.push_back(static_cast<uint8_t>(size));
        } else {
            f.push_back(127);
            for (int i = 7; i >= 0; --i) f.push_back(static_cast<uint8_t>(static_cast<uint64_t>(size) >> (i * 8)));
        }
        f.insert(f.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
        tls.Send(f.data(), f.size());
    }

    void WebSocketLoop(TlsConnection& tls) {
        connected_ = true;
        SetStatus("Handy verbunden, warte auf Bilder");
        std::vector<uint8_t> message;
        int framesThisSecond = 0;
        auto secondStart = std::chrono::steady_clock::now();
        while (!quit_) {
            uint8_t h[2];
            if (!tls.ReadExact(h, 2)) break;
            const bool fin = h[0] & 0x80;
            const uint8_t opcode = h[0] & 0x0F;
            const bool masked = h[1] & 0x80;
            uint64_t len = h[1] & 0x7F;
            if (len == 126) {
                uint8_t e[2];
                if (!tls.ReadExact(e, 2)) break;
                len = (e[0] << 8) | e[1];
            } else if (len == 127) {
                uint8_t e[8];
                if (!tls.ReadExact(e, 8)) break;
                len = 0;
                for (int i = 0; i < 8; ++i) len = (len << 8) | e[i];
            }
            if (len > 32u * 1024 * 1024) break;
            uint8_t mask[4]{};
            if (masked && !tls.ReadExact(mask, 4)) break;
            std::vector<uint8_t> payload(static_cast<size_t>(len));
            if (len && !tls.ReadExact(payload.data(), payload.size())) break;
            if (masked)
                for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i & 3];
            if (opcode == 0x8) {
                SendWs(tls, 0x8, nullptr, 0);
                break;
            }
            if (opcode == 0x9) {
                SendWs(tls, 0xA, payload.data(), payload.size());
                continue;
            }
            if (opcode == 0xA) continue;
            message.insert(message.end(), payload.begin(), payload.end());
            if (!fin) continue;
            if (opcode == 0x2 || opcode == 0x0) {
                int w = 0, h2 = 0;
                if (DecodeJpeg(message, w, h2)) {
                    ++framesThisSecond;
                    const auto now = std::chrono::steady_clock::now();
                    if (now - secondStart >= std::chrono::seconds(1)) {
                        SetStatus("Handy verbunden · " + std::to_string(w) + " × " + std::to_string(h2) + " · " +
                                  std::to_string(framesThisSecond) + " fps");
                        framesThisSecond = 0;
                        secondStart = now;
                    }
                }
                SendWs(tls, 0x1, "1", 1);
            }
            message.clear();
        }
        connected_ = false;
        SetStatus(ReadyText());
    }

    bool DecodeJpeg(const std::vector<uint8_t>& jpeg, int& outW, int& outH) {
        std::lock_guard decodeGuard(decodeLock_);
        if (!wic_ && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_)))) return false;
        IWICStream* stream = nullptr;
        IWICBitmapDecoder* dec = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICFormatConverter* conv = nullptr;
        bool ok = false;
        UINT w = 0, h = 0;
        if (SUCCEEDED(wic_->CreateStream(&stream)) &&
            SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(jpeg.data()), static_cast<DWORD>(jpeg.size()))) &&
            SUCCEEDED(wic_->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &dec)) &&
            SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic_->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(conv->GetSize(&w, &h)) && w >= 16 && h >= 16 && w <= 8192 && h <= 8192) {
            decodeBuf_.resize(static_cast<size_t>(w) * h * 4);
            ok = SUCCEEDED(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(decodeBuf_.size()), decodeBuf_.data()));
        }
        if (conv) conv->Release();
        if (frame) frame->Release();
        if (dec) dec->Release();
        if (stream) stream->Release();
        if (!ok) return false;
        const int ew = static_cast<int>(w) & ~1, eh = static_cast<int>(h) & ~1;
        BgraToNv12(decodeBuf_.data(), static_cast<int>(w) * 4, ew, eh, convertBuf_);
        {
            std::lock_guard g(lock_);
            frame_.swap(convertBuf_);
            frameW_ = ew;
            frameH_ = eh;
            frameTime_ = std::chrono::steady_clock::now();
            ++frameSeq_;
        }
        outW = ew;
        outH = eh;
        return true;
    }

    void BuildIdle() {
        const std::string url = Url();
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = kIdleW;
        bi.bmiHeader.biHeight = -kIdleH;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp) {
            DeleteDC(dc);
            return;
        }
        HGDIOBJ old = SelectObject(dc, bmp);
        RECT all{0, 0, kIdleW, kIdleH};
        HBRUSH bg = CreateSolidBrush(RGB(0x0D, 0x0F, 0x13));
        FillRect(dc, &all, bg);
        DeleteObject(bg);

        const qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(url.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
        const int modules = qr.getSize() + 8;
        const int scale = std::max(2, 440 / modules);
        const int qrPx = modules * scale;
        const int qx = 110, qy = (kIdleH - qrPx) / 2;
        RECT qrRect{qx, qy, qx + qrPx, qy + qrPx};
        HBRUSH white = CreateSolidBrush(RGB(255, 255, 255));
        HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(dc, &qrRect, white);
        for (int y = 0; y < qr.getSize(); ++y)
            for (int x = 0; x < qr.getSize(); ++x)
                if (qr.getModule(x, y)) {
                    RECT m{qx + (x + 4) * scale, qy + (y + 4) * scale, qx + (x + 5) * scale, qy + (y + 5) * scale};
                    FillRect(dc, &m, black);
                }
        DeleteObject(white);
        DeleteObject(black);

        SetBkMode(dc, TRANSPARENT);
        auto font = [](int size, int weight) {
            return CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        };
        auto text = [&](HFONT f, COLORREF color, int x, int y, const std::wstring& s) {
            HGDIOBJ prev = SelectObject(dc, f);
            SetTextColor(dc, color);
            TextOutW(dc, x, y, s.c_str(), static_cast<int>(s.size()));
            SelectObject(dc, prev);
        };
        HFONT title = font(46, FW_SEMIBOLD), body = font(26, FW_NORMAL), mono = font(28, FW_SEMIBOLD);
        const int tx = qx + qrPx + 70;
        int ty = qy + 10;
        const std::wstring wurl(url.begin(), url.end());
        text(title, RGB(0xE8, 0xEB, 0xF1), tx, ty, L"WLAN-Kamera");
        ty += 80;
        const std::wstring steps[] = {L"1.  Handy mit dem gleichen WLAN verbinden",
                                      L"2.  QR-Code scannen oder im Browser öffnen:", L"",
                                      L"3.  Beim ersten Mal Sicherheitswarnung bestätigen",
                                      L"     (entfällt nach Installation des Zertifikats)",
                                      L"4.  Kamera erlauben und „Kamera starten“ tippen"};
        for (const auto& s : steps) {
            if (s.empty()) {
                text(mono, RGB(0x4D, 0x8D, 0xFF), tx + 40, ty, wurl);
                ty += 52;
                continue;
            }
            text(body, RGB(0xB8, 0xBF, 0xCC), tx, ty, s);
            ty += 44;
        }
        DeleteObject(title);
        DeleteObject(body);
        DeleteObject(mono);
        GdiFlush();
        std::vector<uint8_t> nv;
        BgraToNv12(static_cast<const uint8_t*>(bits), kIdleW * 4, kIdleW, kIdleH, nv);
        SelectObject(dc, old);
        DeleteObject(bmp);
        DeleteDC(dc);
        std::lock_guard g(lock_);
        idle_.swap(nv);
    }

    LcHost host_;
    float params_[kParamCount]{};
    std::string page_;
    CredHandle cred_{};
    bool hasCred_ = false;

    SOCKET listen_ = INVALID_SOCKET;
    int port_ = 0;
    std::atomic<bool> running_{false};
    std::atomic<bool> quit_{false};
    std::atomic<bool> connected_{false};
    std::thread acceptThread_;
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<Worker> workers_;
    std::mutex serverLock_;
    std::mutex decodeLock_;
    std::mutex clientsLock_;
    std::vector<SOCKET> clients_;
    std::string address_;
    std::chrono::steady_clock::time_point nextStart_{}, lastAddressCheck_{};

    std::mutex lock_;
    std::string status_ = "Startet ...";
    std::string statusCopy_, textCopy_;
    certs::Bundle certs_;
    std::vector<std::array<uint8_t, 4>> ips_;
    std::vector<uint8_t> frame_, idle_;
    int frameW_ = 0, frameH_ = 0;
    uint64_t frameSeq_ = 0, deliveredSeq_ = 0;
    std::chrono::steady_clock::time_point frameTime_{}, lastIdle_{};

    IWICImagingFactory* wic_ = nullptr;
    std::vector<uint8_t> decodeBuf_, convertBuf_;
};

void* Create(const LcHost* host) {
    try {
        return new WifiCamera(host);
    } catch (const std::exception& e) {
        if (host->log) host->log(host->host_context, LC_LOG_ERROR, e.what());
        return nullptr;
    }
}

void Destroy(void* instance) { delete static_cast<WifiCamera*>(instance); }
void SetParam(void* instance, const char* id, float value) { static_cast<WifiCamera*>(instance)->SetParam(id, value); }
int32_t Process(void* instance, LcFrame* frame) { return static_cast<WifiCamera*>(instance)->Process(frame); }
const char* Status(void* instance) { return static_cast<WifiCamera*>(instance)->Status(); }
const char* GetText(void* instance, const char* id) { return static_cast<WifiCamera*>(instance)->GetText(id); }
int32_t SourceSize(void* instance, int32_t* w, int32_t* h) { return static_cast<WifiCamera*>(instance)->SourceSize(w, h); }
int32_t SourceRead(void* instance, LcFrame* frame) { return static_cast<WifiCamera*>(instance)->SourceRead(frame); }

const LcPluginApi kApi = {LC_API_VERSION, kParams, kParamCount, &Create, &Destroy, &SetParam, &Process, &Status, nullptr, &SourceSize, &SourceRead, &GetText};

}

extern "C" LC_EXPORT const LcPluginApi* lenscord_plugin_get_api(void) { return &kApi; }
