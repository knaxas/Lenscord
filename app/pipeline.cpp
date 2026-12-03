#include "pipeline.h"

#include <mfapi.h>

#include <cstring>

namespace lenscord {

void Pipeline::Start(std::function<void()> requestKeyframe) {
    requestKeyframe_ = std::move(requestKeyframe);
    quit_ = false;
    sourceQuit_ = false;
    thread_ = std::thread([this] { Run(); });
    sourceThread_ = std::thread([this] { SourceLoop(); });
}

void Pipeline::Stop() {
    {
        std::lock_guard g(lock_);
        quit_ = true;
    }
    cv_.notify_all();
    sourceQuit_ = true;
    if (sourceThread_.joinable()) sourceThread_.join();
    if (thread_.joinable()) thread_.join();
}

void Pipeline::Reset(const std::string& codec, int width, int height, int fps) {
    std::lock_guard g(lock_);
    queue_.clear();
    Item it{Item::Reset};
    it.codec = codec;
    it.width = width;
    it.height = height;
    it.fps = fps;
    queue_.push_back(std::move(it));
    cv_.notify_one();
}

void Pipeline::EndStream() {
    std::lock_guard g(lock_);
    queue_.clear();
    queue_.push_back(Item{Item::End});
    cv_.notify_one();
}

void Pipeline::PushVideo(net::Packet&& packet) {
    bool requestKey = false;
    {
        std::lock_guard g(lock_);
        size_t videoItems = 0;
        for (auto& i : queue_) videoItems += i.kind == Item::Video;
        if (videoItems > 8 && !(packet.flags & proto::FlagKeyframe)) {
            std::erase_if(queue_, [](const Item& i) { return i.kind == Item::Video; });
            Item marker{Item::Video};
            queue_.push_back(std::move(marker));
            requestKey = true;
        } else {
            Item it{Item::Video};
            it.packet = std::move(packet);
            queue_.push_back(std::move(it));
        }
    }
    cv_.notify_one();
    if (requestKey && requestKeyframe_) requestKeyframe_();
}

void Pipeline::Run() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    while (true) {
        Item item;
        {
            std::unique_lock g(lock_);
            cv_.wait(g, [&] { return quit_ || !queue_.empty(); });
            if (quit_) break;
            item = std::move(queue_.front());
            queue_.pop_front();
        }

        if (item.kind == Item::Reset) {
            codec_ = item.codec;
            width_ = item.width;
            height_ = item.height;
            fps_ = item.fps;
            bool ok = decoder_.Init(codec_, width_, height_, fps_, allowHardware_);
            if (!ok && allowHardware_) ok = decoder_.Init(codec_, width_, height_, fps_, false);
            needKeyframe_ = true;
            std::lock_guard s(statsLock_);
            stats_.hardware = decoder_.IsHardware();
            stats_.decoderName = decoder_.Name();
            stats_.error = ok ? "" : decoder_.LastError();
            continue;
        }
        if (item.kind == Item::End) {
            decoder_.Shutdown();
            std::lock_guard s(statsLock_);
            stats_ = {};
            continue;
        }

        net::Packet& p = item.packet;
        if (p.payload.size() <= 8) {
            needKeyframe_ = true;
            continue;
        }
        const bool key = (p.flags & proto::FlagKeyframe) != 0;
        if (needKeyframe_ && !key) continue;
        needKeyframe_ = false;

        int64_t pts = 0;
        std::memcpy(&pts, p.payload.data(), 8);
        {
            std::lock_guard s(statsLock_);
            ++inFrames_;
            inBytes_ += p.payload.size();
        }
        auto t0 = std::chrono::steady_clock::now();
        bool ok = decoder_.Decode(p.payload.data() + 8, p.payload.size() - 8, pts, key,
                                  [this](Nv12Frame& f) { OnFrame(f); });
        auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        {
            std::lock_guard s(statsLock_);
            decodeMsAcc_ += ms;
        }
        if (!ok) {
            if (!width_ || !decoder_.Init(codec_, width_, height_, fps_, allowHardware_))
                decoder_.Init(codec_, width_, height_, fps_, false);
            needKeyframe_ = true;
            if (requestKeyframe_) requestKeyframe_();
        }
    }
    decoder_.Shutdown();
    MFShutdown();
    CoUninitialize();
}

void Pipeline::OnFrame(Nv12Frame& frame) {
    if (plugins_) plugins_->Process(frame);
    vcam_.WriteFrame(frame);
    {
        std::lock_guard g(previewLock_);
        std::swap(preview_, frame);
        ++previewSeq_;
    }
    std::lock_guard s(statsLock_);
    ++outFrames_;
    stats_.width = preview_.width;
    stats_.height = preview_.height;
}

void Pipeline::SourceLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    while (!sourceQuit_) {
        if (!plugins_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            continue;
        }
        std::string name, preferred;
        {
            std::lock_guard g(sourcePrefLock_);
            preferred = preferredSource_;
        }
        if (!sourceAllowed_) {
            plugins_->PollSource(sourceFrame_, name, preferred, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        if (plugins_->PollSource(sourceFrame_, name, preferred, true)) {
            {
                std::lock_guard s(statsLock_);
                sourceName_ = name;
                lastSourceFrame_ = std::chrono::steady_clock::now();
                ++inFrames_;
            }
            OnFrame(sourceFrame_);
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
    }
    CoUninitialize();
}

bool Pipeline::TakePreview(Nv12Frame& out, uint64_t& seq) {
    std::lock_guard g(previewLock_);
    if (previewSeq_ == seq || preview_.data.empty()) return false;
    std::swap(out, preview_);
    seq = previewSeq_;
    return true;
}

PipelineStats Pipeline::Stats() {
    std::lock_guard s(statsLock_);
    auto now = std::chrono::steady_clock::now();
    double secs = std::chrono::duration<double>(now - statsStart_).count();
    if (secs >= 1.0) {
        stats_.inputFps = inFrames_ / secs;
        stats_.outputFps = outFrames_ / secs;
        stats_.mbps = inBytes_ * 8.0 / secs / 1e6;
        stats_.decodeMs = inFrames_ ? decodeMsAcc_ / inFrames_ : 0;
        inFrames_ = outFrames_ = inBytes_ = 0;
        decodeMsAcc_ = 0;
        statsStart_ = now;
    }
    stats_.source = now - lastSourceFrame_ < std::chrono::seconds(1) ? sourceName_ : std::string();
    return stats_;
}

}
