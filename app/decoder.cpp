#include "decoder.h"

#include <codecapi.h>
#include <d3d11_4.h>
#include <mferror.h>
#include <strmif.h>

#include <cstring>

using Microsoft::WRL::ComPtr;

namespace lenscord {
namespace {

GUID SubtypeFor(const std::string& codec) { return codec == "hevc" ? MFVideoFormat_HEVC : MFVideoFormat_H264; }

std::string Narrow(const wchar_t* w) {
    if (!w) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

bool EnumDecoders(const std::string& codec, IMFActivate*** acts, UINT32* count) {
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, SubtypeFor(codec)};
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
                           MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, nullptr,
                           acts, count);
    return SUCCEEDED(hr) && *count > 0;
}

void ReleaseActivates(IMFActivate** acts, UINT32 count) {
    for (UINT32 i = 0; i < count; ++i) acts[i]->Release();
    CoTaskMemFree(acts);
}

void CopyPlanes(const uint8_t* y, const uint8_t* uv, size_t pitch, Nv12Frame& out) {
    const int w = out.width, h = out.height;
    uint8_t* dst = out.data.data();
    for (int r = 0; r < h; ++r) std::memcpy(dst + static_cast<size_t>(r) * w, y + r * pitch, w);
    dst += static_cast<size_t>(w) * h;
    for (int r = 0; r < h / 2; ++r) std::memcpy(dst + static_cast<size_t>(r) * w, uv + r * pitch, w);
}

}

bool Decoder::IsCodecAvailable(const std::string& codec) {
    IMFActivate** acts = nullptr;
    UINT32 n = 0;
    bool ok = EnumDecoders(codec, &acts, &n);
    if (acts) ReleaseActivates(acts, n);
    return ok;
}

bool Decoder::SetupD3D() {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   ARRAYSIZE(levels), D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if (FAILED(hr)) return false;
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(device_.As(&mt))) mt->SetMultithreadProtected(TRUE);
    UINT token = 0;
    if (FAILED(MFCreateDXGIDeviceManager(&token, &manager_))) return false;
    return SUCCEEDED(manager_->ResetDevice(device_.Get(), token));
}

bool Decoder::Init(const std::string& codec, int width, int height, int fps, bool allowHardware) {
    Shutdown();
    error_.clear();

    IMFActivate** acts = nullptr;
    UINT32 n = 0;
    if (!EnumDecoders(codec, &acts, &n)) {
        error_ = codec == "hevc" ? "Kein HEVC-Decoder installiert (HEVC-Videoerweiterungen aus dem Microsoft Store)"
                                 : "Kein H.264-Decoder gefunden";
        if (acts) ReleaseActivates(acts, n);
        return false;
    }
    HRESULT hr = acts[0]->ActivateObject(IID_PPV_ARGS(&mft_));
    wchar_t* friendly = nullptr;
    UINT32 len = 0;
    if (SUCCEEDED(acts[0]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendly, &len))) {
        name_ = Narrow(friendly);
        CoTaskMemFree(friendly);
    }
    ReleaseActivates(acts, n);
    if (FAILED(hr)) {
        error_ = "Decoder konnte nicht erstellt werden";
        return false;
    }

    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(mft_->GetAttributes(&attrs))) {
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        UINT32 aware = 0;
        attrs->GetUINT32(MF_SA_D3D11_AWARE, &aware);
        if (allowHardware && aware && SetupD3D() &&
            SUCCEEDED(mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(manager_.Get())))) {
            hardware_ = true;
        } else {
            manager_.Reset();
            context_.Reset();
            device_.Reset();
        }
    }
    ComPtr<ICodecAPI> codecApi;
    if (SUCCEEDED(mft_.As(&codecApi))) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_BOOL;
        v.boolVal = VARIANT_TRUE;
        codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &v);
    }

    ComPtr<IMFMediaType> in;
    MFCreateMediaType(&in);
    in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    in->SetGUID(MF_MT_SUBTYPE, SubtypeFor(codec));
    MFSetAttributeSize(in.Get(), MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(in.Get(), MF_MT_FRAME_RATE, fps > 0 ? fps : 30, 1);
    MFSetAttributeRatio(in.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    hr = mft_->SetInputType(0, in.Get(), 0);
    if (FAILED(hr)) {
        error_ = "Decoder unterstützt " + std::to_string(width) + "x" + std::to_string(height) + " nicht";
        Shutdown();
        return false;
    }
    if (!NegotiateOutput()) {
        error_ = "Decoder liefert kein NV12";
        Shutdown();
        return false;
    }
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

void Decoder::Shutdown() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        if (hardware_) mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    }
    mft_.Reset();
    staging_.Reset();
    manager_.Reset();
    context_.Reset();
    device_.Reset();
    hardware_ = false;
    codedWidth_ = codedHeight_ = displayWidth_ = displayHeight_ = 0;
}

bool Decoder::NegotiateOutput() {
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> t;
        HRESULT hr = mft_->GetOutputAvailableType(0, i, &t);
        if (hr == MF_E_NO_MORE_TYPES || FAILED(hr)) return false;
        GUID sub{};
        t->GetGUID(MF_MT_SUBTYPE, &sub);
        if (sub != MFVideoFormat_NV12) continue;
        if (FAILED(mft_->SetOutputType(0, t.Get(), 0))) return false;
        break;
    }
    ComPtr<IMFMediaType> cur;
    if (FAILED(mft_->GetOutputCurrentType(0, &cur))) return false;
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &w, &h);
    codedWidth_ = static_cast<int>(w);
    codedHeight_ = static_cast<int>(h);
    MFVideoArea area{};
    if (SUCCEEDED(cur->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr)) &&
        area.Area.cx > 0 && area.Area.cy > 0) {
        displayWidth_ = area.Area.cx;
        displayHeight_ = area.Area.cy;
    } else {
        displayWidth_ = codedWidth_;
        displayHeight_ = codedHeight_;
    }
    staging_.Reset();
    return SUCCEEDED(mft_->GetOutputStreamInfo(0, &streamInfo_));
}

bool Decoder::Decode(const uint8_t* data, size_t size, int64_t ptsUs, bool keyframe, const FrameCallback& cb) {
    if (!mft_ || size == 0) return false;
    ComPtr<IMFSample> sample;
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(MFCreateSample(&sample)) || FAILED(MFCreateMemoryBuffer(static_cast<DWORD>(size), &buffer))) return false;
    BYTE* dst = nullptr;
    if (FAILED(buffer->Lock(&dst, nullptr, nullptr))) return false;
    std::memcpy(dst, data, size);
    buffer->Unlock();
    buffer->SetCurrentLength(static_cast<DWORD>(size));
    sample->AddBuffer(buffer.Get());
    sample->SetSampleTime(ptsUs * 10);
    if (keyframe) sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);

    HRESULT hr = mft_->ProcessInput(0, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        if (!Drain(cb)) return false;
        hr = mft_->ProcessInput(0, sample.Get(), 0);
    }
    if (FAILED(hr)) {
        error_ = "ProcessInput fehlgeschlagen";
        return false;
    }
    return Drain(cb);
}

bool Decoder::Drain(const FrameCallback& cb) {
    for (int guard = 0; guard < 64; ++guard) {
        const bool mftProvides =
            (streamInfo_.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
        MFT_OUTPUT_DATA_BUFFER ob{};
        ComPtr<IMFSample> own;
        if (!mftProvides) {
            ComPtr<IMFMediaBuffer> b;
            DWORD bytes = streamInfo_.cbSize ? streamInfo_.cbSize
                                             : static_cast<DWORD>(codedWidth_ * codedHeight_ * 3 / 2);
            if (FAILED(MFCreateSample(&own)) || FAILED(MFCreateMemoryBuffer(bytes, &b))) return false;
            own->AddBuffer(b.Get());
            ob.pSample = own.Get();
        }
        DWORD status = 0;
        HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        ComPtr<IMFSample> out;
        if (mftProvides) {
            out.Attach(ob.pSample);
        } else {
            out = own;
        }

        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (!NegotiateOutput()) return false;
            continue;
        }
        if (FAILED(hr)) {
            error_ = "ProcessOutput fehlgeschlagen";
            return false;
        }
        if (out && ExtractFrame(out.Get(), frame_)) cb(frame_);
    }
    return true;
}

bool Decoder::ExtractFrame(IMFSample* sample, Nv12Frame& out) {
    LONGLONG t = 0;
    sample->GetSampleTime(&t);
    out.ptsUs = t / 10;
    out.width = displayWidth_ & ~1;
    out.height = displayHeight_ & ~1;
    if (out.width <= 0 || out.height <= 0) return false;
    out.data.resize(static_cast<size_t>(out.width) * out.height * 3 / 2);

    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(sample->GetBufferByIndex(0, &buf))) return false;

    ComPtr<IMFDXGIBuffer> dxgi;
    if (SUCCEEDED(buf.As(&dxgi)) && context_) {
        ComPtr<ID3D11Texture2D> tex;
        UINT sub = 0;
        if (FAILED(dxgi->GetResource(IID_PPV_ARGS(&tex))) || FAILED(dxgi->GetSubresourceIndex(&sub))) return false;
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        D3D11_TEXTURE2D_DESC sd{};
        if (staging_) staging_->GetDesc(&sd);
        if (!staging_ || sd.Width != d.Width || sd.Height != d.Height || sd.Format != d.Format) {
            staging_.Reset();
            sd = {};
            sd.Width = d.Width;
            sd.Height = d.Height;
            sd.MipLevels = 1;
            sd.ArraySize = 1;
            sd.Format = d.Format;
            sd.SampleDesc.Count = 1;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(device_->CreateTexture2D(&sd, nullptr, &staging_))) return false;
        }
        context_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, tex.Get(), sub, nullptr);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        const auto* base = static_cast<const uint8_t*>(m.pData);
        if (static_cast<int>(d.Width) >= out.width && static_cast<int>(d.Height) >= out.height)
            CopyPlanes(base, base + static_cast<size_t>(m.RowPitch) * d.Height, m.RowPitch, out);
        context_->Unmap(staging_.Get(), 0);
        return true;
    }

    ComPtr<IMF2DBuffer> b2;
    if (SUCCEEDED(buf.As(&b2))) {
        BYTE* scan0 = nullptr;
        LONG pitch = 0;
        if (FAILED(b2->Lock2D(&scan0, &pitch)) || pitch <= 0) return false;
        CopyPlanes(scan0, scan0 + static_cast<size_t>(pitch) * codedHeight_, static_cast<size_t>(pitch), out);
        b2->Unlock2D();
        return true;
    }
    BYTE* p = nullptr;
    DWORD len = 0;
    if (FAILED(buf->Lock(&p, nullptr, &len))) return false;
    const size_t need = static_cast<size_t>(codedWidth_) * codedHeight_ * 3 / 2;
    if (len >= need) CopyPlanes(p, p + static_cast<size_t>(codedWidth_) * codedHeight_, codedWidth_, out);
    buf->Unlock();
    return len >= need;
}

}
