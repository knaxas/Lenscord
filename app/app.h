#pragma once
#include <d3d11.h>

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "device_manager.h"
#include "pipeline.h"
#include "preview.h"
#include "settings.h"
#include "vcam_host.h"

struct ImFont;

namespace lenscord {

class App {
public:
    bool Init(ID3D11Device* device, ID3D11DeviceContext* context, float dpiScale);
    void Shutdown();
    void Tick();
    void DrawUI();
    void LoadFonts(float dpiScale);

private:
    StreamConfig ResolveConfig(const DeviceInfo& dev, DeviceSettings& ds) const;
    void StartStreaming(const std::string& key);
    void StopStreaming();
    void RestartIfActive(const std::string& key);
    void UpdateVcamFormats();
    void FollowConsumerFormat();
    const DeviceInfo* FindDevice(const std::string& key) const;
    std::string ActiveKey();
    void SetActiveKey(const std::string& key);
    void Post(std::function<void()> fn);
    static int AutoBitrate(int w, int h, int fps, const std::string& codec);

    void ApplyTheme();
    void DrawHeader();
    void DrawDeviceList();
    void DrawPreview();
    void DrawSettings();
    void DrawStreamSettings(const DeviceInfo& dev);
    void DrawVirtualCameraSettings();
    void DrawStatusBar();

    Settings settings_;
    VcamHost vcam_;
    Pipeline pipeline_{vcam_};
    DeviceManager devices_;
    Preview preview_;
    Nv12Frame previewFrame_;
    uint64_t previewSeq_ = 0;
    std::chrono::steady_clock::time_point lastFrameTime_{};

    std::vector<DeviceInfo> snapshot_;
    std::string selected_;
    std::mutex activeLock_;
    std::string activeKey_;
    StreamConfig currentConfig_;

    std::mutex postLock_;
    std::vector<std::function<void()>> posted_;

    bool driverInstalled_ = false;
    bool driverOutdated_ = false;
    bool vcamSupported_ = false;
    bool hevcAvailable_ = false;
    std::string installMessage_;
    ConsumerInfo consumer_;
    ConsumerInfo followed_;
    PipelineStats stats_;
    std::chrono::steady_clock::time_point nextSlowTick_{};

    std::string controlsDevice_;
    float zoom_ = 1.0f;
    bool torch_ = false;

    float dpi_ = 1.0f;
    ImFont* fontRegular_ = nullptr;
    ImFont* fontBold_ = nullptr;
    ImFont* fontSmall_ = nullptr;
    ImFont* fontTitle_ = nullptr;
};

}
