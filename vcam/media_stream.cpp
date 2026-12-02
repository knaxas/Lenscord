#include "vcam.h"

#include <algorithm>

namespace lenscord::vcam {

namespace {
LONGLONG QpcNow() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
}

MediaStream::MediaStream(MediaSource* source) : source_(source) {
    ++g_objectCount;
    source_->AddRef();
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    qpcFreq_ = f.QuadPart;
}

MediaStream::~MediaStream() {
    StopWorker();
    if (quitEvent_) CloseHandle(quitEvent_);
    --g_objectCount;
}

HRESULT MediaStream::Initialize(const std::vector<Mode>& modes) {
    HRESULT hr = MFCreateEventQueue(&queue_);
    if (FAILED(hr)) return hr;

    std::vector<ComPtr<IMFMediaType>> types;
    std::vector<IMFMediaType*> raw;
    for (const Mode& m : modes) {
        ComPtr<IMFMediaType> t;
        if (SUCCEEDED(CreateNV12Type(m, &t))) {
            raw.push_back(t.Get());
            types.push_back(t);
        }
    }
    if (raw.empty()) return E_FAIL;

    hr = MFCreateStreamDescriptor(0, static_cast<DWORD>(raw.size()), raw.data(), &descriptor_);
    if (FAILED(hr)) return hr;
    ComPtr<IMFMediaTypeHandler> handler;
    hr = descriptor_->GetMediaTypeHandler(&handler);
    if (FAILED(hr)) return hr;
    hr = handler->SetCurrentMediaType(raw[0]);
    if (FAILED(hr)) return hr;

    hr = descriptor_.As(&attributes_);
    if (FAILED(hr)) return hr;
    attributes_->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE);
    attributes_->SetUINT32(MF_DEVICESTREAM_STREAM_ID, 0);
    attributes_->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
    attributes_->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color);

    quitEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    return quitEvent_ ? S_OK : HRESULT_FROM_WIN32(GetLastError());
}

STDMETHODIMP MediaStream::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEventGenerator) || riid == __uuidof(IMFMediaStream) ||
        riid == __uuidof(IMFMediaStream2)) {
        *ppv = static_cast<IMFMediaStream2*>(this);
    } else if (riid == __uuidof(IKsControl)) {
        *ppv = static_cast<IKsControl*>(this);
    } else {
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}
STDMETHODIMP_(ULONG) MediaStream::AddRef() { return ++ref_; }
STDMETHODIMP_(ULONG) MediaStream::Release() {
    ULONG r = --ref_;
    if (r == 0) delete this;
    return r;
}

STDMETHODIMP MediaStream::BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) {
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    return queue_->BeginGetEvent(cb, state);
}
STDMETHODIMP MediaStream::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** ev) {
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    return queue_->EndGetEvent(result, ev);
}
STDMETHODIMP MediaStream::GetEvent(DWORD flags, IMFMediaEvent** ev) {
    ComPtr<IMFMediaEventQueue> q;
    {
        std::lock_guard g(lock_);
        if (shutdown_) return MF_E_SHUTDOWN;
        q = queue_;
    }
    return q->GetEvent(flags, ev);
}
STDMETHODIMP MediaStream::QueueEvent(MediaEventType met, REFGUID ext, HRESULT status, const PROPVARIANT* value) {
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    return queue_->QueueEventParamVar(met, ext, status, value);
}

STDMETHODIMP MediaStream::GetMediaSource(IMFMediaSource** source) {
    if (!source) return E_POINTER;
    std::lock_guard g(lock_);
    if (shutdown_ || !source_) return MF_E_SHUTDOWN;
    *source = source_;
    source_->AddRef();
    return S_OK;
}

STDMETHODIMP MediaStream::GetStreamDescriptor(IMFStreamDescriptor** sd) {
    if (!sd) return E_POINTER;
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    *sd = descriptor_.Get();
    (*sd)->AddRef();
    return S_OK;
}

STDMETHODIMP MediaStream::RequestSample(IUnknown* token) {
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    if (state_ != MF_STREAM_STATE_RUNNING) return MF_E_MEDIA_SOURCE_WRONGSTATE;
    if (pendingTokens_.size() > 16) pendingTokens_.pop_front();
    pendingTokens_.emplace_back(token);
    return S_OK;
}

STDMETHODIMP MediaStream::SetStreamState(MF_STREAM_STATE state) {
    {
        std::lock_guard g(lock_);
        if (shutdown_) return MF_E_SHUTDOWN;
        if (state == state_) return S_OK;
    }
    switch (state) {
        case MF_STREAM_STATE_RUNNING:
            return Start();
        case MF_STREAM_STATE_STOPPED:
            return Stop();
        case MF_STREAM_STATE_PAUSED: {
            std::lock_guard g(lock_);
            state_ = MF_STREAM_STATE_PAUSED;
            return S_OK;
        }
        default:
            return MF_E_INVALID_STATE_TRANSITION;
    }
}

STDMETHODIMP MediaStream::GetStreamState(MF_STREAM_STATE* state) {
    if (!state) return E_POINTER;
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    *state = state_;
    return S_OK;
}

STDMETHODIMP MediaStream::KsProperty(PKSPROPERTY, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}
STDMETHODIMP MediaStream::KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}
STDMETHODIMP MediaStream::KsEvent(PKSEVENT, ULONG, LPVOID, ULONG, ULONG*) {
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

HRESULT MediaStream::Start() {
    StopWorker();
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;

    ComPtr<IMFMediaTypeHandler> handler;
    ComPtr<IMFMediaType> type;
    HRESULT hr = descriptor_->GetMediaTypeHandler(&handler);
    if (SUCCEEDED(hr)) hr = handler->GetCurrentMediaType(&type);
    if (FAILED(hr)) return hr;

    UINT32 w = 0, h = 0, num = 0, den = 1;
    MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h);
    MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &num, &den);
    current_ = {w, h, den ? std::max<UINT32>(1, num / den) : 30};

    allocator_.Reset();
    hr = MFCreateVideoSampleAllocatorEx(IID_PPV_ARGS(&allocator_));
    if (SUCCEEDED(hr)) hr = allocator_->InitializeSampleAllocator(8, type.Get());
    if (FAILED(hr)) return hr;

    frames_.Open();
    if (shm::Header* hdr = frames_.Header()) {
        InterlockedExchange(&hdr->consumerWidth, static_cast<LONG>(w));
        InterlockedExchange(&hdr->consumerHeight, static_cast<LONG>(h));
        InterlockedExchange(&hdr->consumerFps, static_cast<LONG>(current_.fps));
        InterlockedExchange64(&hdr->consumerHeartbeat, static_cast<LONG64>(GetTickCount64()));
    }

    state_ = MF_STREAM_STATE_RUNNING;
    lastDeliverQpc_ = 0;
    ResetEvent(quitEvent_);
    worker_ = std::thread([this] { WorkerLoop(); });
    return queue_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, nullptr);
}

HRESULT MediaStream::Stop() {
    StopWorker();
    std::lock_guard g(lock_);
    if (shutdown_) return MF_E_SHUTDOWN;
    state_ = MF_STREAM_STATE_STOPPED;
    pendingTokens_.clear();
    if (shm::Header* hdr = frames_.Header()) {
        InterlockedExchange(&hdr->consumerWidth, 0);
        InterlockedExchange(&hdr->consumerHeight, 0);
        InterlockedExchange(&hdr->consumerFps, 0);
    }
    return queue_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
}

void MediaStream::Shutdown() {
    StopWorker();
    MediaSource* src = nullptr;
    {
        std::lock_guard g(lock_);
        if (shutdown_) return;
        shutdown_ = true;
        state_ = MF_STREAM_STATE_STOPPED;
        pendingTokens_.clear();
        if (shm::Header* hdr = frames_.Header()) {
            InterlockedExchange(&hdr->consumerWidth, 0);
            InterlockedExchange(&hdr->consumerHeight, 0);
            InterlockedExchange(&hdr->consumerFps, 0);
        }
        frames_.Close();
        if (allocator_) allocator_->UninitializeSampleAllocator();
        allocator_.Reset();
        queue_->Shutdown();
        src = source_;
        source_ = nullptr;
    }
    if (src) src->Release();
}

void MediaStream::StopWorker() {
    if (worker_.joinable()) {
        SetEvent(quitEvent_);
        worker_.join();
    }
}

void MediaStream::WorkerLoop() {
    const double intervalMs = 1000.0 / std::max<UINT32>(1, current_.fps);
    const LONGLONG intervalQpc = static_cast<LONGLONG>(qpcFreq_ / std::max<UINT32>(1, current_.fps));

    while (true) {
        HANDLE frameEvent = frames_.FrameEvent();
        if (!frameEvent && frames_.Open()) frameEvent = frames_.FrameEvent();

        HANDLE handles[2] = {quitEvent_, frameEvent};
        DWORD count = frameEvent ? 2 : 1;
        DWORD timeout = static_cast<DWORD>(std::max(1.0, intervalMs));
        DWORD r = WaitForMultipleObjects(count, handles, FALSE, timeout);
        if (r == WAIT_OBJECT_0) break;

        const LONGLONG now = QpcNow();
        const LONGLONG since = now - lastDeliverQpc_;
        bool live = false;
        if (shm::Header* hdr = frames_.Header()) {
            live = (GetTickCount64() - static_cast<ULONGLONG>(hdr->writerHeartbeat)) < 500;
        }

        if (r == WAIT_OBJECT_0 + 1) {
            if (since < intervalQpc * 3 / 4) continue;
        } else if (live && since < intervalQpc * 3) {
            continue;
        }
        Deliver();
    }
}

void MediaStream::Deliver() {
    ComPtr<IUnknown> token;
    ComPtr<IMFVideoSampleAllocatorEx> allocator;
    {
        std::lock_guard g(lock_);
        if (shutdown_ || state_ != MF_STREAM_STATE_RUNNING || pendingTokens_.empty()) return;
        token = pendingTokens_.front();
        pendingTokens_.pop_front();
        allocator = allocator_;
    }

    ComPtr<IMFSample> sample;
    if (FAILED(allocator->AllocateSample(&sample))) return;
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample->GetBufferByIndex(0, &buffer))) return;

    const int w = static_cast<int>(current_.width), h = static_cast<int>(current_.height);
    BYTE* scan0 = nullptr;
    LONG pitch = 0;
    ComPtr<IMF2DBuffer> buffer2d;
    bool locked2d = SUCCEEDED(buffer.As(&buffer2d)) && SUCCEEDED(buffer2d->Lock2D(&scan0, &pitch));
    DWORD maxLen = 0;
    if (!locked2d) {
        if (FAILED(buffer->Lock(&scan0, &maxLen, nullptr))) return;
        pitch = w;
    }

    bool filled = false;
    shm::Header* hdr = frames_.Header();
    const ULONGLONG tick = GetTickCount64();
    if (hdr && hdr->latestSlot >= 0 && (tick - static_cast<ULONGLONG>(hdr->writerHeartbeat)) < 2000) {
        for (int attempt = 0; attempt < 3 && !filled; ++attempt) {
            const LONG64 slot = hdr->latestSlot;
            if (slot < 0 || slot >= static_cast<LONG64>(shm::kSlotCount)) break;
            const shm::Slot& s = hdr->slots[slot];
            const LONG64 seq1 = s.seq;
            if (seq1 & 1) continue;
            MemoryBarrier();
            const int sw = s.width, sh = s.height;
            if (sw <= 0 || sh <= 0 || static_cast<uint32_t>(sw) > shm::kMaxWidth ||
                static_cast<uint32_t>(sh) > shm::kMaxHeight)
                break;
            ScaleNV12(shm::SlotData(frames_.Base(), static_cast<uint32_t>(slot)), sw, sh, scan0, w, h, pitch,
                      hdr->mirror != 0);
            MemoryBarrier();
            filled = (s.seq == seq1);
        }
    }
    if (!filled) FillNoSignal(scan0, w, h, pitch, tick);

    if (locked2d) {
        buffer2d->Unlock2D();
    } else {
        buffer->Unlock();
    }
    buffer->SetCurrentLength(static_cast<DWORD>(w * h * 3 / 2));

    sample->SetSampleTime(MFGetSystemTime());
    sample->SetSampleDuration(10'000'000LL / std::max<UINT32>(1, current_.fps));
    sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    if (token) sample->SetUnknown(MFSampleExtension_Token, token.Get());

    lastDeliverQpc_ = QpcNow();
    if (hdr) InterlockedExchange64(&hdr->consumerHeartbeat, static_cast<LONG64>(tick));

    std::lock_guard g(lock_);
    if (!shutdown_) queue_->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
}

}
