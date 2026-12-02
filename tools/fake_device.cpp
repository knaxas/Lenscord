#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <codecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../common/protocol.h"

using Microsoft::WRL::ComPtr;
using namespace lenscord;

static std::mutex g_sendLock;

static bool SendAll(SOCKET s, const void* d, size_t n) {
    auto* p = static_cast<const char*>(d);
    while (n) {
        int r = send(s, p, static_cast<int>(n), 0);
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}
static bool RecvAll(SOCKET s, void* d, size_t n) {
    auto* p = static_cast<char*>(d);
    while (n) {
        int r = recv(s, p, static_cast<int>(n), 0);
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}
static bool SendPacket(SOCKET s, proto::Type t, uint16_t flags, const void* d, size_t n) {
    std::lock_guard g(g_sendLock);
    proto::Header h{static_cast<uint32_t>(n), static_cast<uint16_t>(t), flags};
    return SendAll(s, &h, sizeof(h)) && (n == 0 || SendAll(s, d, n));
}
static int JsonInt(const std::string& j, const char* key, int def) {
    auto p = j.find(std::string("\"") + key + "\"");
    if (p == std::string::npos) return def;
    p = j.find(':', p);
    return p == std::string::npos ? def : std::atoi(j.c_str() + p + 1);
}

struct Encoder {
    ComPtr<IMFTransform> mft;
    int w = 0, h = 0;
    bool Init(int width, int height, int fps, int bitrate) {
        w = width;
        h = height;
        MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, MFVideoFormat_H264};
        IMFActivate** acts = nullptr;
        UINT32 n = 0;
        MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, nullptr, &out, &acts, &n);
        if (!n) return false;
        acts[0]->ActivateObject(IID_PPV_ARGS(&mft));
        for (UINT32 i = 0; i < n; ++i) acts[i]->Release();
        CoTaskMemFree(acts);
        ComPtr<ICodecAPI> api;
        if (SUCCEEDED(mft.As(&api))) {
            VARIANT v{};
            v.vt = VT_BOOL;
            v.boolVal = VARIANT_TRUE;
            api->SetValue(&CODECAPI_AVLowLatencyMode, &v);
            v.vt = VT_UI4;
            v.ulVal = 0;
            api->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &v);
            v.ulVal = fps * 2;
            api->SetValue(&CODECAPI_AVEncMPVGOPSize, &v);
        }
        ComPtr<IMFMediaType> ot, it;
        MFCreateMediaType(&ot);
        ot->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        ot->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        ot->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
        MFSetAttributeSize(ot.Get(), MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(ot.Get(), MF_MT_FRAME_RATE, fps, 1);
        ot->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        ot->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        if (FAILED(mft->SetOutputType(0, ot.Get(), 0))) return false;
        MFCreateMediaType(&it);
        it->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        it->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(it.Get(), MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(it.Get(), MF_MT_FRAME_RATE, fps, 1);
        it->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (FAILED(mft->SetInputType(0, it.Get(), 0))) return false;
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
        return true;
    }
    void Encode(const std::vector<uint8_t>& nv12, int64_t pts100ns, bool forceKey, std::vector<uint8_t>& out, bool& key) {
        out.clear();
        key = false;
        if (forceKey) {
            ComPtr<ICodecAPI> api;
            if (SUCCEEDED(mft.As(&api))) {
                VARIANT v{};
                v.vt = VT_UI4;
                v.ulVal = 1;
                api->SetValue(&CODECAPI_AVEncVideoForceKeyFrame, &v);
            }
        }
        ComPtr<IMFSample> s;
        ComPtr<IMFMediaBuffer> b;
        MFCreateSample(&s);
        MFCreateMemoryBuffer(static_cast<DWORD>(nv12.size()), &b);
        BYTE* p;
        b->Lock(&p, nullptr, nullptr);
        std::memcpy(p, nv12.data(), nv12.size());
        b->Unlock();
        b->SetCurrentLength(static_cast<DWORD>(nv12.size()));
        s->AddBuffer(b.Get());
        s->SetSampleTime(pts100ns);
        s->SetSampleDuration(166666);
        mft->ProcessInput(0, s.Get(), 0);
        while (true) {
            MFT_OUTPUT_STREAM_INFO info{};
            mft->GetOutputStreamInfo(0, &info);
            ComPtr<IMFSample> os;
            ComPtr<IMFMediaBuffer> ob;
            MFCreateSample(&os);
            MFCreateMemoryBuffer(info.cbSize ? info.cbSize : w * h * 2, &ob);
            os->AddBuffer(ob.Get());
            MFT_OUTPUT_DATA_BUFFER db{};
            db.pSample = os.Get();
            DWORD status = 0;
            HRESULT hr = mft->ProcessOutput(0, 1, &db, &status);
            if (db.pEvents) db.pEvents->Release();
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT || FAILED(hr)) break;
            UINT32 clean = 0;
            if (SUCCEEDED(os->GetUINT32(MFSampleExtension_CleanPoint, &clean)) && clean) key = true;
            ComPtr<IMFMediaBuffer> cb;
            os->ConvertToContiguousBuffer(&cb);
            DWORD len = 0;
            cb->Lock(&p, nullptr, &len);
            out.insert(out.end(), p, p + len);
            cb->Unlock();
        }
    }
};

static void FillPattern(std::vector<uint8_t>& f, int w, int h, int frame) {
    f.resize(static_cast<size_t>(w) * h * 3 / 2);
    for (int y = 0; y < h; ++y) {
        uint8_t* row = f.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) row[x] = static_cast<uint8_t>(16 + ((x + frame * 8) * 219 / w) % 220);
    }
    const int bs = h / 6, bx = (frame * 12) % (w - bs), by = h / 2 - bs / 2;
    for (int y = by; y < by + bs; ++y) std::memset(f.data() + static_cast<size_t>(y) * w + bx, 235, bs);
    uint8_t* uv = f.data() + static_cast<size_t>(w) * h;
    for (int y = 0; y < h / 2; ++y)
        for (int x = 0; x < w / 2; ++x) {
            uv[y * w + x * 2] = static_cast<uint8_t>(64 + (x * 128) / (w / 2));
            uv[y * w + x * 2 + 1] = static_cast<uint8_t>(64 + (y * 128) / (h / 2));
        }
}

int main() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);

    SOCKET ls = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(proto::kDevicePort);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(ls, 1) != 0) {
        printf("bind failed\n");
        return 1;
    }
    printf("fake device listening on 127.0.0.1:%d\n", proto::kDevicePort);

    while (true) {
        SOCKET s = accept(ls, nullptr, nullptr);
        if (s == INVALID_SOCKET) continue;
        printf("PC connected\n");
        const char* hello =
            R"J({"proto":1,"name":"Testgerät (Simulator)","model":"sim","platform":"ios","codecs":["h264"],)J"
            R"("cameras":[{"id":"sim0","name":"Testbild","facing":"back","maxZoom":4.0,"torch":true,)"
            R"("modes":[{"w":3840,"h":2160,"fps":[60,30]},{"w":1920,"h":1080,"fps":[60,30]},{"w":1280,"h":720,"fps":[60,30]}]}]})";
        SendPacket(s, proto::Type::Hello, 0, hello, std::strlen(hello));

        std::atomic<bool> run{false}, alive{true}, forceKey{false};
        std::atomic<int> cw{0}, ch{0}, cfps{30}, cbr{0};
        std::atomic<int> generation{0};
        std::thread reader([&] {
            proto::Header h{};
            while (RecvAll(s, &h, sizeof(h))) {
                std::string body(h.length, '\0');
                if (h.length && !RecvAll(s, body.data(), h.length)) break;
                auto t = static_cast<proto::Type>(h.type);
                if (t == proto::Type::Start) {
                    printf("START %s\n", body.c_str());
                    cw = JsonInt(body, "width", 1920);
                    ch = JsonInt(body, "height", 1080);
                    cfps = JsonInt(body, "fps", 30);
                    cbr = JsonInt(body, "bitrate", 20000000);
                    ++generation;
                    run = true;
                } else if (t == proto::Type::Stop) {
                    run = false;
                } else if (t == proto::Type::KeyframeRequest) {
                    forceKey = true;
                } else if (t == proto::Type::Control) {
                    printf("CONTROL %s\n", body.c_str());
                }
            }
            alive = false;
            run = false;
        });

        int activeGen = -1;
        Encoder enc;
        std::vector<uint8_t> frame, out;
        int n = 0;
        auto next = std::chrono::steady_clock::now();
        while (alive) {
            if (!run) {
                Sleep(10);
                activeGen = -1;
                continue;
            }
            if (activeGen != generation) {
                activeGen = generation;
                enc = Encoder{};
                if (!enc.Init(cw, ch, cfps, cbr)) {
                    const char* err = R"({"state":"error","message":"Encoder-Init fehlgeschlagen"})";
                    SendPacket(s, proto::Type::Status, 0, err, std::strlen(err));
                    run = false;
                    continue;
                }
                char st[256];
                std::snprintf(st, sizeof(st), R"({"state":"streaming","width":%d,"height":%d,"fps":%d,"codec":"h264","bitrate":%d})",
                              cw.load(), ch.load(), cfps.load(), cbr.load());
                SendPacket(s, proto::Type::Status, 0, st, std::strlen(st));
                n = 0;
                forceKey = true;
                next = std::chrono::steady_clock::now();
            }
            FillPattern(frame, cw, ch, n);
            bool key = false;
            const int64_t pts = static_cast<int64_t>(n) * 10'000'000 / cfps;
            enc.Encode(frame, pts, forceKey.exchange(false), out, key);
            if (!out.empty()) {
                std::vector<uint8_t> pkt(8 + out.size());
                const int64_t us = pts / 10;
                std::memcpy(pkt.data(), &us, 8);
                std::memcpy(pkt.data() + 8, out.data(), out.size());
                if (!SendPacket(s, proto::Type::Video, key ? proto::FlagKeyframe : 0, pkt.data(), pkt.size())) break;
            }
            if (n % (cfps * 2) == 0) printf("frame %d (%zu bytes%s)\n", n, out.size(), key ? ", key" : "");
            ++n;
            next += std::chrono::microseconds(1'000'000 / cfps);
            std::this_thread::sleep_until(next);
        }
        closesocket(s);
        reader.join();
        printf("PC disconnected\n");
    }
}
