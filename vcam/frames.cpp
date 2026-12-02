#include "vcam.h"

#include <sddl.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace lenscord::vcam {

SharedFrames::~SharedFrames() { Close(); }

bool SharedFrames::Open() {
    if (view_) return true;

    PSECURITY_DESCRIPTOR sd = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(shm::kObjectSddl, SDDL_REVISION_1, &sd, nullptr);
    SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};

    const DWORD hi = static_cast<DWORD>(shm::kTotalBytes >> 32);
    const DWORD lo = static_cast<DWORD>(shm::kTotalBytes & 0xFFFFFFFF);
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, sd ? &sa : nullptr, PAGE_READWRITE, hi, lo,
                                        shm::kMappingName);
    const bool existed = mapping && GetLastError() == ERROR_ALREADY_EXISTS;
    HANDLE ev = mapping ? CreateEventW(sd ? &sa : nullptr, FALSE, FALSE, shm::kFrameEventName) : nullptr;
    if (sd) LocalFree(sd);

    if (!mapping || !ev) {
        if (ev) CloseHandle(ev);
        if (mapping) CloseHandle(mapping);
        return false;
    }
    void* view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!view) {
        CloseHandle(ev);
        CloseHandle(mapping);
        return false;
    }

    auto* hdr = static_cast<shm::Header*>(view);
    if (!existed || hdr->magic != shm::kMagic || hdr->version != shm::kVersion) {
        std::memset(hdr, 0, sizeof(shm::Header));
        hdr->latestSlot = -1;
        hdr->version = shm::kVersion;
        MemoryBarrier();
        hdr->magic = shm::kMagic;
    }
    mapping_ = mapping;
    event_ = ev;
    view_ = view;
    header_ = hdr;
    return true;
}

void SharedFrames::Close() {
    if (view_) UnmapViewOfFile(view_);
    if (event_) CloseHandle(event_);
    if (mapping_) CloseHandle(mapping_);
    view_ = nullptr;
    header_ = nullptr;
    event_ = nullptr;
    mapping_ = nullptr;
}

namespace {

struct Tap {
    int i0, i1;
    int w;
};

void BuildTaps(std::vector<Tap>& taps, int dstLen, int cropOff, int cropLen, bool mirror) {
    taps.resize(dstLen);
    const double scale = static_cast<double>(cropLen) / dstLen;
    for (int d = 0; d < dstLen; ++d) {
        const int dd = mirror ? (dstLen - 1 - d) : d;
        double s = (dd + 0.5) * scale - 0.5;
        if (s < 0) s = 0;
        int i0 = static_cast<int>(s);
        if (i0 > cropLen - 1) i0 = cropLen - 1;
        int i1 = std::min(i0 + 1, cropLen - 1);
        int w = static_cast<int>((s - i0) * 256.0 + 0.5);
        taps[d] = {cropOff + i0, cropOff + i1, std::clamp(w, 0, 256)};
    }
}

void ScalePlane(const uint8_t* src, int spitch, int cropX, int cropY, int cropW, int cropH, uint8_t* dst, int dw,
                int dh, int dpitch, int channels, bool mirror) {
    if (!mirror && cropW == dw && cropH == dh) {
        for (int y = 0; y < dh; ++y)
            std::memcpy(dst + static_cast<size_t>(y) * dpitch,
                        src + static_cast<size_t>(cropY + y) * spitch + static_cast<size_t>(cropX) * channels,
                        static_cast<size_t>(dw) * channels);
        return;
    }
    thread_local std::vector<Tap> xt, yt;
    BuildTaps(xt, dw, cropX, cropW, mirror);
    BuildTaps(yt, dh, cropY, cropH, false);

    for (int y = 0; y < dh; ++y) {
        const Tap& ty = yt[y];
        const uint8_t* r0 = src + static_cast<size_t>(ty.i0) * spitch;
        const uint8_t* r1 = src + static_cast<size_t>(ty.i1) * spitch;
        const int wy1 = ty.w, wy0 = 256 - ty.w;
        uint8_t* out = dst + static_cast<size_t>(y) * dpitch;
        if (channels == 1) {
            for (int x = 0; x < dw; ++x) {
                const Tap& tx = xt[x];
                const int wx1 = tx.w, wx0 = 256 - tx.w;
                const int top = r0[tx.i0] * wx0 + r0[tx.i1] * wx1;
                const int bot = r1[tx.i0] * wx0 + r1[tx.i1] * wx1;
                out[x] = static_cast<uint8_t>((top * wy0 + bot * wy1 + 32768) >> 16);
            }
        } else {
            for (int x = 0; x < dw; ++x) {
                const Tap& tx = xt[x];
                const int wx1 = tx.w, wx0 = 256 - tx.w;
                const int a = tx.i0 * 2, b = tx.i1 * 2;
                for (int c = 0; c < 2; ++c) {
                    const int top = r0[a + c] * wx0 + r0[b + c] * wx1;
                    const int bot = r1[a + c] * wx0 + r1[b + c] * wx1;
                    out[x * 2 + c] = static_cast<uint8_t>((top * wy0 + bot * wy1 + 32768) >> 16);
                }
            }
        }
    }
}

}

void ScaleNV12(const uint8_t* src, int sw, int sh, uint8_t* dst, int dw, int dh, int dpitch, bool mirror) {
    int cropW = sw, cropH = sh;
    if (static_cast<int64_t>(sw) * dh > static_cast<int64_t>(sh) * dw) {
        cropW = static_cast<int>(static_cast<int64_t>(sh) * dw / dh);
    } else {
        cropH = static_cast<int>(static_cast<int64_t>(sw) * dh / dw);
    }
    cropW = std::max(2, cropW & ~1);
    cropH = std::max(2, cropH & ~1);
    const int cropX = ((sw - cropW) / 2) & ~1;
    const int cropY = ((sh - cropH) / 2) & ~1;

    ScalePlane(src, sw, cropX, cropY, cropW, cropH, dst, dw, dh, dpitch, 1, mirror);
    const uint8_t* srcUV = src + static_cast<size_t>(sw) * sh;
    uint8_t* dstUV = dst + static_cast<size_t>(dpitch) * dh;
    ScalePlane(srcUV, sw, cropX / 2, cropY / 2, cropW / 2, cropH / 2, dstUV, dw / 2, dh / 2, dpitch, 2, mirror);
}

void FillNoSignal(uint8_t* dst, int dw, int dh, int dpitch, uint64_t tick) {
    for (int y = 0; y < dh; ++y) std::memset(dst + static_cast<size_t>(y) * dpitch, 28, dw);
    const int barH = std::max(2, dh / 90) & ~1;
    const int barW = dw / 4;
    const int pos = static_cast<int>((tick / 8) % static_cast<uint64_t>(std::max(1, dw - barW)));
    const int y0 = (dh / 2 - barH / 2) & ~1;
    for (int y = y0; y < y0 + barH && y < dh; ++y) std::memset(dst + static_cast<size_t>(y) * dpitch + pos, 120, barW);
    uint8_t* uv = dst + static_cast<size_t>(dpitch) * dh;
    for (int y = 0; y < dh / 2; ++y) {
        uint8_t* row = uv + static_cast<size_t>(y) * dpitch;
        for (int x = 0; x < dw / 2; ++x) {
            const bool accent = (y * 2 >= y0 && y * 2 < y0 + barH && x * 2 >= pos && x * 2 < pos + barW);
            row[x * 2] = accent ? 170 : 128;
            row[x * 2 + 1] = accent ? 110 : 128;
        }
    }
}

}
