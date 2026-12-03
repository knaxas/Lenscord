#pragma once
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "decoder.h"
#include "net.h"
#include "plugin_manager.h"
#include "vcam_host.h"

namespace lenscord {

struct PipelineStats {
    double inputFps = 0;
    double outputFps = 0;
    double mbps = 0;
    double decodeMs = 0;
    bool hardware = false;
    std::string decoderName;
    std::string error;
    int width = 0, height = 0;
    std::string source;
};

class Pipeline {
public:
    explicit Pipeline(VcamHost& vcam) : vcam_(vcam) {}
    ~Pipeline() { Stop(); }

    void Start(std::function<void()> requestKeyframe);
    void Stop();

    void Reset(const std::string& codec, int width, int height, int fps);
    void PushVideo(net::Packet&& packet);
    void EndStream();
    void SetHardwareDecoding(bool on) { allowHardware_ = on; }
    void SetPlugins(PluginManager* plugins) { plugins_ = plugins; }
    void SetSourceAllowed(bool allowed) { sourceAllowed_ = allowed; }
    void SetPreferredSource(const std::string& id) {
        std::lock_guard g(sourcePrefLock_);
        preferredSource_ = id;
    }

    bool TakePreview(Nv12Frame& out, uint64_t& seq);
    PipelineStats Stats();

private:
    struct Item {
        enum Kind { Reset, Video, End } kind;
        net::Packet packet;
        std::string codec;
        int width = 0, height = 0, fps = 0;
    };
    void Run();
    void OnFrame(Nv12Frame& frame);
    void SourceLoop();

    VcamHost& vcam_;
    PluginManager* plugins_ = nullptr;
    std::function<void()> requestKeyframe_;
    std::thread thread_;
    std::mutex lock_;
    std::condition_variable cv_;
    std::deque<Item> queue_;
    bool quit_ = false;
    std::atomic<bool> allowHardware_{true};
    std::thread sourceThread_;
    std::atomic<bool> sourceQuit_{false};
    std::atomic<bool> sourceAllowed_{false};
    Nv12Frame sourceFrame_;
    std::string sourceName_;
    std::mutex sourcePrefLock_;
    std::string preferredSource_;
    std::chrono::steady_clock::time_point lastSourceFrame_{};

    Decoder decoder_;
    std::string codec_;
    int width_ = 0, height_ = 0, fps_ = 0;
    bool needKeyframe_ = true;

    std::mutex previewLock_;
    Nv12Frame preview_;
    uint64_t previewSeq_ = 0;

    std::mutex statsLock_;
    PipelineStats stats_;
    uint64_t inFrames_ = 0, outFrames_ = 0, inBytes_ = 0;
    double decodeMsAcc_ = 0;
    std::chrono::steady_clock::time_point statsStart_ = std::chrono::steady_clock::now();
};

}
