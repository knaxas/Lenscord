#include "vcam.h"

#include <cstdio>
#include <algorithm>

namespace lenscord::vcam {

std::vector<Mode> LoadModes() {
    std::vector<Mode> modes;
    FILE* f = nullptr;
    if (_wfopen_s(&f, shm::kFormatsFile, L"r") == 0 && f) {
        unsigned w = 0, h = 0, fps = 0;
        while (fscanf_s(f, "%u %u %u", &w, &h, &fps) == 3) {
            if (w < 16 || h < 16 || w > shm::kMaxWidth || h > shm::kMaxHeight || (w & 1) || (h & 1)) continue;
            if (fps < 1 || fps > 480) continue;
            bool dup = std::any_of(modes.begin(), modes.end(),
                                   [&](const Mode& m) { return m.width == w && m.height == h && m.fps == fps; });
            if (!dup) modes.push_back({w, h, fps});
            if (modes.size() >= 64) break;
        }
        fclose(f);
    }
    if (modes.empty()) {
        modes = {{1920, 1080, 30}, {1920, 1080, 60}, {3840, 2160, 30}, {3840, 2160, 60},
                 {2560, 1440, 30}, {1280, 720, 30},  {1280, 720, 60},  {640, 360, 30}};
    }
    return modes;
}

HRESULT CreateNV12Type(const Mode& m, IMFMediaType** out) {
    ComPtr<IMFMediaType> t;
    HRESULT hr = MFCreateMediaType(&t);
    if (FAILED(hr)) return hr;
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, m.width, m.height);
    MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, m.fps, 1);
    MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE_RANGE_MAX, m.fps, 1);
    MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE_RANGE_MIN, m.fps, 1);
    MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    t->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    t->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
    t->SetUINT32(MF_MT_DEFAULT_STRIDE, m.width);
    t->SetUINT32(MF_MT_SAMPLE_SIZE, m.width * m.height * 3 / 2);
    t->SetUINT32(MF_MT_AVG_BITRATE, m.width * m.height * 12 * m.fps);
    t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    *out = t.Detach();
    return S_OK;
}

MediaSource::MediaSource() { ++g_objectCount; }
MediaSource::~MediaSource() { --g_objectCount; }

HRESULT MediaSource::Initialize(IMFAttributes* activateAttributes) {
    HRESULT hr = MFCreateEventQueue(&queue_);
    if (FAILED(hr)) return hr;
    hr = MFCreateAttributes(&attributes_, 8);
    if (FAILED(hr)) return hr;
    if (activateAttributes) activateAttributes->CopyAllItems(attributes_.Get());

    stream_ = new (std::nothrow) MediaStream(this);
    if (!stream_) return E_OUTOFMEMORY;
    hr = stream_->Initialize(LoadModes());
    if (FAILED(hr)) return hr;

    IMFStreamDescriptor* sd = stream_->Descriptor();
    hr = MFCreatePresentationDescriptor(1, &sd, &descriptor_);
    if (FAILED(hr)) return hr;
    return descriptor_->SelectStream(0);
}

STDMETHODIMP MediaSource::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEventGenerator) || riid == __uuidof(IMFMediaSource) ||
        riid == __uuidof(IMFMediaSourceEx)) {
        *ppv = static_cast<IMFMediaSourceEx*>(this);
    } else if (riid == __uuidof(IMFGetService)) {
        *ppv = static_cast<IMFGetService*>(this);
    } else if (riid == __uuidof(IKsControl)) {
        *ppv = static_cast<IKsControl*>(this);
    } else {
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}
STDMETHODIMP_(ULONG) MediaSource::AddRef() { return ++ref_; }
STDMETHODIMP_(ULONG) MediaSource::Release() {
    ULONG r = --ref_;
    if (r == 0) delete this;
    return r;
}

STDMETHODIMP MediaSource::BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) {
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    return queue_->BeginGetEvent(cb, state);
}
STDMETHODIMP MediaSource::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** ev) {
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    return queue_->EndGetEvent(result, ev);
}
STDMETHODIMP MediaSource::GetEvent(DWORD flags, IMFMediaEvent** ev) {
    ComPtr<IMFMediaEventQueue> q;
    {
        std::lock_guard g(lock_);
        if (shutdown_) return MF_E_SHUTDOWN;
        q = queue_;
    }
    return q->GetEvent(flags, ev);
}
STDMETHODIMP MediaSource::QueueEvent(MediaEventType met, REFGUID ext, HRESULT status, const PROPVARIANT* value) {
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    return queue_->QueueEventParamVar(met, ext, status, value);
}

STDMETHODIMP MediaSource::CreatePresentationDescriptor(IMFPresentationDescriptor** pd) {
    if (!pd) return E_POINTER;
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    return descriptor_->Clone(pd);
}

STDMETHODIMP MediaSource::GetCharacteristics(DWORD* characteristics) {
    if (!characteristics) return E_POINTER;
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    *characteristics = MFMEDIASOURCE_IS_LIVE;
    return S_OK;
}

STDMETHODIMP MediaSource::Pause() { return MF_E_INVALID_STATE_TRANSITION; }

STDMETHODIMP MediaSource::Start(IMFPresentationDescriptor* pd, const GUID* timeFormat, const PROPVARIANT* startPosition) {
    if (!pd) return E_INVALIDARG;
    if (timeFormat && *timeFormat != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;

    DWORD count = 0;
    HRESULT hr = pd->GetStreamDescriptorCount(&count);
    if (FAILED(hr)) return hr;
    bool selected = false;
    for (DWORD i = 0; i < count; ++i) {
        BOOL sel = FALSE;
        ComPtr<IMFStreamDescriptor> sd;
        if (FAILED(pd->GetStreamDescriptorByIndex(i, &sel, &sd))) continue;
        DWORD id = 0;
        sd->GetStreamIdentifier(&id);
        if (id == 0 && sel) selected = true;
    }

    if (selected) {
        hr = queue_->QueueEventParamUnk(streamAnnounced_ ? MEUpdatedStream : MENewStream, GUID_NULL, S_OK,
                                        static_cast<IMFMediaStream*>(stream_));
        if (FAILED(hr)) return hr;
        streamAnnounced_ = true;
    }

    PROPVARIANT time;
    PropVariantInit(&time);
    time.vt = VT_I8;
    time.hVal.QuadPart = MFGetSystemTime();
    hr = queue_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &time);
    if (FAILED(hr)) return hr;
    (void)startPosition;

    if (selected) {
        hr = stream_->Start();
        if (FAILED(hr)) return hr;
    }
    started_ = true;
    return S_OK;
}

STDMETHODIMP MediaSource::Stop() {
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    stream_->Stop();
    started_ = false;
    return queue_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
}

STDMETHODIMP MediaSource::Shutdown() {
    MediaStream* stream = nullptr;
    {
        std::lock_guard g(lock_);
        if (shutdown_) return MF_E_SHUTDOWN;
        shutdown_ = true;
        queue_->Shutdown();
        stream = stream_;
        stream_ = nullptr;
    }
    if (stream) {
        stream->Shutdown();
        stream->Release();
    }
    return S_OK;
}

STDMETHODIMP MediaSource::GetSourceAttributes(IMFAttributes** attributes) {
    if (!attributes) return E_POINTER;
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    *attributes = attributes_.Get();
    (*attributes)->AddRef();
    return S_OK;
}

STDMETHODIMP MediaSource::GetStreamAttributes(DWORD streamId, IMFAttributes** attributes) {
    if (!attributes) return E_POINTER;
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    if (streamId != 0) return MF_E_INVALIDSTREAMNUMBER;
    *attributes = stream_->Attributes();
    (*attributes)->AddRef();
    return S_OK;
}

STDMETHODIMP MediaSource::SetD3DManager(IUnknown*) { return S_OK; }

STDMETHODIMP MediaSource::GetService(REFGUID, REFIID, LPVOID* object) {
    if (object) *object = nullptr;
    return MF_E_UNSUPPORTED_SERVICE;
}

STDMETHODIMP MediaSource::KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}
STDMETHODIMP MediaSource::KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}
STDMETHODIMP MediaSource::KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

Activator::Activator() { ++g_objectCount; }
Activator::~Activator() { --g_objectCount; }

HRESULT Activator::Initialize() { return MFCreateAttributes(&attrs_, 4); }

STDMETHODIMP Activator::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFAttributes) || riid == __uuidof(IMFActivate)) {
        *ppv = static_cast<IMFActivate*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}
STDMETHODIMP_(ULONG) Activator::AddRef() { return ++ref_; }
STDMETHODIMP_(ULONG) Activator::Release() {
    ULONG r = --ref_;
    if (r == 0) delete this;
    return r;
}

STDMETHODIMP Activator::ActivateObject(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    std::lock_guard g(lock_);
    if (!source_) {
        MediaSource* src = new (std::nothrow) MediaSource();
        if (!src) return E_OUTOFMEMORY;
        HRESULT hr = src->Initialize(attrs_.Get());
        if (FAILED(hr)) {
            src->Shutdown();
            src->Release();
            return hr;
        }
        source_.Attach(src);
    }
    return source_->QueryInterface(riid, ppv);
}

STDMETHODIMP Activator::ShutdownObject() {
    std::lock_guard g(lock_);
    if (source_) {
        source_->Shutdown();
        source_.Reset();
    }
    return S_OK;
}

STDMETHODIMP Activator::DetachObject() {
    std::lock_guard g(lock_);
    source_.Reset();
    return S_OK;
}

}
