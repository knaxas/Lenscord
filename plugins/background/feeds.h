#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace feeds {

template <class F>
void Rows(int begin, int end, const F& fn) {
    const int threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 4);
    if (end - begin < 64 || threads == 1) {
        for (int i = begin; i < end; ++i) fn(i);
        return;
    }
    std::atomic<int> next{begin};
    auto work = [&] {
        for (int i; (i = next.fetch_add(16)) < end;)
            for (int j = i; j < std::min(i + 16, end); ++j) fn(j);
    };
    std::vector<std::thread> pool;
    for (int t = 1; t < threads; ++t) pool.emplace_back(work);
    work();
    for (auto& t : pool) t.join();
}

inline uint8_t Clamp8(float v) { return static_cast<uint8_t>(std::clamp(v + 0.5f, 0.0f, 255.0f)); }

struct Mapping {
    float scaleX = 1, scaleY = 1, offX = 0, offY = 0;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

inline Mapping Fit(int sw, int sh, int dw, int dh, bool cover) {
    Mapping m;
    const float s = cover ? std::max(static_cast<float>(dw) / sw, static_cast<float>(dh) / sh)
                          : std::min(static_cast<float>(dw) / sw, static_cast<float>(dh) / sh);
    m.scaleX = m.scaleY = 1.0f / s;
    const float outW = sw * s, outH = sh * s;
    m.offX = (dw - outW) * 0.5f;
    m.offY = (dh - outH) * 0.5f;
    m.x0 = std::max(0, static_cast<int>(std::ceil(m.offX)));
    m.y0 = std::max(0, static_cast<int>(std::ceil(m.offY)));
    m.x1 = std::min(dw, static_cast<int>(m.offX + outW));
    m.y1 = std::min(dh, static_cast<int>(m.offY + outH));
    return m;
}

inline void ScaleNv12(const uint8_t* sy, int pitchY, const uint8_t* suv, int pitchUV, int sw, int sh, uint8_t* dst, int dw, int dh, bool cover) {
    const Mapping m = Fit(sw, sh, dw, dh, cover);
    uint8_t* duv = dst + static_cast<size_t>(dw) * dh;
    Rows(0, dh, [&](int y) {
        uint8_t* row = dst + static_cast<size_t>(y) * dw;
        if (y < m.y0 || y >= m.y1) {
            std::memset(row, 16, dw);
            return;
        }
        const float fy = std::clamp((y + 0.5f - m.offY) * m.scaleY - 0.5f, 0.0f, static_cast<float>(sh - 1));
        const int y0 = static_cast<int>(fy), y1 = std::min(y0 + 1, sh - 1);
        const int wy = static_cast<int>((fy - y0) * 256);
        const uint8_t* r0 = sy + static_cast<size_t>(y0) * pitchY;
        const uint8_t* r1 = sy + static_cast<size_t>(y1) * pitchY;
        for (int x = 0; x < dw; ++x) {
            if (x < m.x0 || x >= m.x1) {
                row[x] = 16;
                continue;
            }
            const float fx = std::clamp((x + 0.5f - m.offX) * m.scaleX - 0.5f, 0.0f, static_cast<float>(sw - 1));
            const int x0 = static_cast<int>(fx), x1 = std::min(x0 + 1, sw - 1);
            const int wx = static_cast<int>((fx - x0) * 256);
            const int top = r0[x0] * (256 - wx) + r0[x1] * wx;
            const int bot = r1[x0] * (256 - wx) + r1[x1] * wx;
            row[x] = static_cast<uint8_t>((top * (256 - wy) + bot * wy) >> 16);
        }
    });
    Rows(0, dh / 2, [&](int y) {
        uint8_t* row = duv + static_cast<size_t>(y) * dw;
        const int py = y * 2;
        for (int x = 0; x < dw / 2; ++x) {
            const int px = x * 2;
            if (py < m.y0 || py >= m.y1 || px < m.x0 || px >= m.x1) {
                row[x * 2] = row[x * 2 + 1] = 128;
                continue;
            }
            const int sx = std::clamp(static_cast<int>(((px + 1 - m.offX) * m.scaleX) * 0.5f), 0, sw / 2 - 1);
            const int syy = std::clamp(static_cast<int>(((py + 1 - m.offY) * m.scaleY) * 0.5f), 0, sh / 2 - 1);
            const uint8_t* c = suv + static_cast<size_t>(syy) * pitchUV + sx * 2;
            row[x * 2] = c[0];
            row[x * 2 + 1] = c[1];
        }
    });
}

inline void ScaleBgraToNv12(const uint8_t* src, int pitch, int sw, int sh, uint8_t* dst, int dw, int dh) {
    const Mapping m = Fit(sw, sh, dw, dh, false);
    uint8_t* duv = dst + static_cast<size_t>(dw) * dh;
    auto sample = [&](int x, int y, float& r, float& g, float& b) {
        const float fx = std::clamp((x + 0.5f - m.offX) * m.scaleX - 0.5f, 0.0f, static_cast<float>(sw - 1));
        const float fy = std::clamp((y + 0.5f - m.offY) * m.scaleY - 0.5f, 0.0f, static_cast<float>(sh - 1));
        const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
        const int x1 = std::min(x0 + 1, sw - 1), y1 = std::min(y0 + 1, sh - 1);
        const float ax = fx - x0, ay = fy - y0;
        const uint8_t* p00 = src + static_cast<size_t>(y0) * pitch + x0 * 4;
        const uint8_t* p01 = src + static_cast<size_t>(y0) * pitch + x1 * 4;
        const uint8_t* p10 = src + static_cast<size_t>(y1) * pitch + x0 * 4;
        const uint8_t* p11 = src + static_cast<size_t>(y1) * pitch + x1 * 4;
        auto mix = [&](int c) {
            const float top = p00[c] + (p01[c] - p00[c]) * ax;
            const float bot = p10[c] + (p11[c] - p10[c]) * ax;
            return (top + (bot - top) * ay) / 255.0f;
        };
        b = mix(0);
        g = mix(1);
        r = mix(2);
    };
    Rows(0, dh, [&](int y) {
        uint8_t* row = dst + static_cast<size_t>(y) * dw;
        uint8_t* crow = duv + static_cast<size_t>(y / 2) * dw;
        for (int x = 0; x < dw; ++x) {
            if (y < m.y0 || y >= m.y1 || x < m.x0 || x >= m.x1) {
                row[x] = 16;
                if (!(x & 1) && !(y & 1)) crow[x] = crow[x + 1] = 128;
                continue;
            }
            float r, g, b;
            sample(x, y, r, g, b);
            const float yy = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            row[x] = Clamp8(16 + 219 * yy);
            if (!(x & 1) && !(y & 1)) {
                crow[x] = Clamp8(128 + 224 * (b - yy) / 1.8556f);
                crow[x + 1] = Clamp8(128 + 224 * (r - yy) / 1.5748f);
            }
        }
    });
}

class Feed {
public:
    virtual ~Feed() = default;

    void Start(int w, int h) {
        Stop();
        w_ = w & ~1;
        h_ = h & ~1;
        {
            std::lock_guard g(lock_);
            front_.clear();
            error_.clear();
        }
        back_.assign(static_cast<size_t>(w_) * h_ * 3 / 2, 0);
        quit_ = false;
        thread_ = std::thread([this] { Run(); });
    }

    void Stop() {
        quit_ = true;
        if (thread_.joinable()) thread_.join();
    }

    template <class F>
    bool With(const F& fn) {
        std::lock_guard g(lock_);
        if (front_.empty()) return false;
        fn(front_.data(), front_.data() + static_cast<size_t>(w_) * h_);
        return true;
    }

    std::string Error() {
        std::lock_guard g(lock_);
        return error_;
    }

    int Width() const { return w_; }
    int Height() const { return h_; }

protected:
    virtual void Run() = 0;

    void Publish() {
        std::lock_guard g(lock_);
        if (front_.size() != back_.size()) front_.resize(back_.size());
        front_.swap(back_);
    }

    void Fail(const std::string& e) {
        std::lock_guard g(lock_);
        error_ = e;
    }

    bool SleepUntil(std::chrono::steady_clock::time_point t) {
        while (!quit_) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= t) return true;
            std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(t - now, std::chrono::milliseconds(20)));
        }
        return false;
    }

    std::atomic<bool> quit_{false};
    int w_ = 0, h_ = 0;
    std::vector<uint8_t> back_;

private:
    std::mutex lock_;
    std::vector<uint8_t> front_;
    std::string error_;
    std::thread thread_;
};

class VideoFeed : public Feed {
public:
    explicit VideoFeed(std::wstring path) : path_(std::move(path)) {}
    ~VideoFeed() override { Stop(); }

private:
    void Run() override {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION, MFSTARTUP_LITE);
        Play();
        MFShutdown();
        CoUninitialize();
    }

    void Play() {
        IMFAttributes* attr = nullptr;
        IMFSourceReader* reader = nullptr;
        MFCreateAttributes(&attr, 1);
        attr->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
        HRESULT hr = MFCreateSourceReaderFromURL(path_.c_str(), attr, &reader);
        attr->Release();
        if (FAILED(hr)) {
            Fail("Video konnte nicht geöffnet werden");
            return;
        }
        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);
        IMFMediaType* type = nullptr;
        MFCreateMediaType(&type);
        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        hr = reader->SetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, type);
        type->Release();
        if (FAILED(hr)) {
            Fail("Videoformat wird nicht unterstützt");
            reader->Release();
            return;
        }
        UINT32 vw = 0, vh = 0;
        auto readType = [&] {
            IMFMediaType* cur = nullptr;
            if (SUCCEEDED(reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &cur))) {
                MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &vw, &vh);
                cur->Release();
            }
        };
        readType();

        LONGLONG firstTs = -1;
        auto clockStart = std::chrono::steady_clock::now();
        int emptyLoops = 0;
        while (!quit_) {
            DWORD flags = 0;
            LONGLONG ts = 0;
            IMFSample* sample = nullptr;
            hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr, &flags, &ts, &sample);
            if (FAILED(hr)) {
                Fail("Video konnte nicht gelesen werden");
                break;
            }
            if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) readType();
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (sample) sample->Release();
                if (++emptyLoops > 3) {
                    Fail("Video enthält keine abspielbaren Bilder");
                    break;
                }
                PROPVARIANT pos;
                PropVariantInit(&pos);
                pos.vt = VT_I8;
                pos.hVal.QuadPart = 0;
                reader->SetCurrentPosition(GUID_NULL, pos);
                firstTs = -1;
                continue;
            }
            if (!sample) continue;
            emptyLoops = 0;
            if (firstTs < 0) {
                firstTs = ts;
                clockStart = std::chrono::steady_clock::now();
            }
            const auto due = clockStart + std::chrono::microseconds((ts - firstTs) / 10);
            if (std::chrono::steady_clock::now() - due > std::chrono::milliseconds(250)) {
                firstTs = ts;
                clockStart = std::chrono::steady_clock::now();
            }
            if (!SleepUntil(due)) {
                sample->Release();
                break;
            }
            IMFMediaBuffer* buffer = nullptr;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer))) {
                IMF2DBuffer* b2 = nullptr;
                BYTE* scan0 = nullptr;
                LONG pitch = 0;
                DWORD maxLen = 0, curLen = 0;
                bool locked2d = SUCCEEDED(buffer->QueryInterface(IID_PPV_ARGS(&b2))) && SUCCEEDED(b2->Lock2D(&scan0, &pitch));
                if (!locked2d && SUCCEEDED(buffer->Lock(&scan0, &maxLen, &curLen))) pitch = static_cast<LONG>(vw);
                if (scan0 && pitch > 0 && vw >= 2 && vh >= 2) {
                    ScaleNv12(scan0, pitch, scan0 + static_cast<size_t>(pitch) * vh, pitch, static_cast<int>(vw) & ~1, static_cast<int>(vh) & ~1,
                              back_.data(), w_, h_, true);
                    Publish();
                }
                if (locked2d) {
                    b2->Unlock2D();
                } else if (scan0) {
                    buffer->Unlock();
                }
                if (b2) b2->Release();
                buffer->Release();
            }
            sample->Release();
        }
        reader->Release();
    }

    std::wstring path_;
};

class ScreenFeed : public Feed {
public:
    explicit ScreenFeed(int monitor) : monitor_(monitor) {}
    ~ScreenFeed() override { Stop(); }

private:
    void Run() override {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (!quit_) {
            if (!Capture()) {
                for (int i = 0; i < 20 && !quit_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        CoUninitialize();
    }

    bool Capture() {
        IDXGIFactory1* factory = nullptr;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
            Fail("Bildschirmaufnahme nicht verfügbar");
            return false;
        }
        IDXGIAdapter1* adapter = nullptr;
        IDXGIOutput* output = nullptr;
        int index = 0;
        for (UINT a = 0; !output && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
            for (UINT o = 0;; ++o) {
                IDXGIOutput* out = nullptr;
                if (adapter->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
                if (++index == monitor_) {
                    output = out;
                    break;
                }
                out->Release();
            }
            if (!output) {
                adapter->Release();
                adapter = nullptr;
            }
        }
        factory->Release();
        if (!output) {
            Fail("Bildschirm " + std::to_string(monitor_) + " nicht gefunden");
            return false;
        }

        ID3D11Device* device = nullptr;
        ID3D11DeviceContext* ctx = nullptr;
        IDXGIOutput1* output1 = nullptr;
        IDXGIOutputDuplication* dup = nullptr;
        ID3D11Texture2D* staging = nullptr;
        bool ok = SUCCEEDED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &ctx)) &&
                  SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(&output1)));
        HRESULT dupHr = ok ? output1->DuplicateOutput(device, &dup) : E_FAIL;
        if (ok && FAILED(dupHr)) {
            Fail(dupHr == DXGI_ERROR_UNSUPPORTED ? "Bildschirmaufnahme auf diesem Grafikchip nicht möglich"
                                                 : "Bildschirmaufnahme gerade nicht möglich");
            ok = false;
        }
        bool captured = false;
        auto next = std::chrono::steady_clock::now();
        while (ok && !quit_) {
            DXGI_OUTDUPL_FRAME_INFO info{};
            IDXGIResource* res = nullptr;
            const HRESULT hr = dup->AcquireNextFrame(100, &info, &res);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
            if (FAILED(hr)) break;
            if (info.LastPresentTime.QuadPart != 0 || !captured) {
                ID3D11Texture2D* tex = nullptr;
                if (SUCCEEDED(res->QueryInterface(IID_PPV_ARGS(&tex)))) {
                    D3D11_TEXTURE2D_DESC d{};
                    tex->GetDesc(&d);
                    D3D11_TEXTURE2D_DESC sd{};
                    if (staging) staging->GetDesc(&sd);
                    if (!staging || sd.Width != d.Width || sd.Height != d.Height || sd.Format != d.Format) {
                        if (staging) staging->Release();
                        staging = nullptr;
                        D3D11_TEXTURE2D_DESC n = d;
                        n.Usage = D3D11_USAGE_STAGING;
                        n.BindFlags = 0;
                        n.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                        n.MiscFlags = 0;
                        n.MipLevels = 1;
                        n.ArraySize = 1;
                        device->CreateTexture2D(&n, nullptr, &staging);
                    }
                    if (staging) {
                        ctx->CopyResource(staging, tex);
                        D3D11_MAPPED_SUBRESOURCE map{};
                        if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
                            ScaleBgraToNv12(static_cast<const uint8_t*>(map.pData), static_cast<int>(map.RowPitch), static_cast<int>(d.Width),
                                            static_cast<int>(d.Height), back_.data(), w_, h_);
                            ctx->Unmap(staging, 0);
                            Publish();
                            captured = true;
                        }
                    }
                    tex->Release();
                }
            }
            res->Release();
            dup->ReleaseFrame();
            next += std::chrono::milliseconds(33);
            if (!SleepUntil(next)) break;
            if (std::chrono::steady_clock::now() > next + std::chrono::milliseconds(100)) next = std::chrono::steady_clock::now();
        }
        if (staging) staging->Release();
        if (dup) dup->Release();
        if (output1) output1->Release();
        if (ctx) ctx->Release();
        if (device) device->Release();
        output->Release();
        if (adapter) adapter->Release();
        return captured;
    }

    int monitor_;
};

}
