#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "net.h"

namespace lenscord {

struct CameraMode {
    int width = 0;
    int height = 0;
    std::vector<int> fps;
    int MaxFps() const { return fps.empty() ? 0 : fps.front(); }
};

struct CameraInfo {
    std::string id;
    std::string name;
    std::string facing;
    std::vector<CameraMode> modes;
    double maxZoom = 1.0;
    bool torch = false;
};

enum class DeviceState {
    Detected,
    NeedsApp,
    Unauthorized,
    Ready,
    Streaming,
};

struct DeviceInfo {
    std::string key;
    std::string platform;
    std::string name;
    std::string model;
    DeviceState state = DeviceState::Detected;
    std::string message;
    std::vector<std::string> codecs;
    std::vector<CameraInfo> cameras;
    int streamWidth = 0, streamHeight = 0, streamFps = 0, streamBitrate = 0;
    std::string streamCodec;
};

struct StreamConfig {
    std::string cameraId;
    int width = 1920;
    int height = 1080;
    int fps = 30;
    std::string codec = "h264";
    int bitrate = 0;
};

class DeviceManager {
public:
    struct Callbacks {
        std::function<void(const std::string& key, net::Packet&& video)> onVideo;
        std::function<void(const std::string& key, const DeviceInfo& info)> onStreamStarted;
        std::function<void(const std::string& key)> onStreamEnded;
        std::function<void(const std::string& key)> onDeviceReady;
    };

    ~DeviceManager() { Stop(); }
    void Start(Callbacks cb);
    void Stop();

    std::vector<DeviceInfo> Snapshot();
    bool UsbmuxAvailable() const { return usbmuxAvailable_; }
    bool AdbAvailable() const { return adbAvailable_; }

    bool StartStream(const std::string& key, const StreamConfig& cfg);
    bool StopStream(const std::string& key);
    bool SendControl(const std::string& key, const std::string& json);
    bool RequestKeyframe(const std::string& key);

private:
    struct Entry {
        DeviceInfo info;
        int muxId = 0;
        bool present = true;
        std::shared_ptr<net::Connection> conn;
        std::thread reader;
        std::chrono::steady_clock::time_point nextAttempt{};
    };

    void DiscoveryLoop();
    void TryConnect(const std::string& key);
    void ReaderLoop(std::string key, std::shared_ptr<net::Connection> conn);
    void ApplyHello(DeviceInfo& info, const std::vector<uint8_t>& json);
    std::shared_ptr<net::Connection> ConnectionFor(const std::string& key);

    Callbacks cb_;
    std::mutex lock_;
    std::map<std::string, std::unique_ptr<Entry>> devices_;
    std::thread discovery_;
    std::atomic<bool> quit_{false};
    std::atomic<bool> usbmuxAvailable_{false};
    std::atomic<bool> adbAvailable_{false};
};

const char* StateText(DeviceState s);

}
