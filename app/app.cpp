#include "app.h"

#include <shlobj.h>

#include <algorithm>
#include <nlohmann/json.hpp>

namespace lenscord {

bool App::Init(ID3D11Device* device, ID3D11DeviceContext* context, float dpiScale) {
    dpi_ = dpiScale;
    settings_.Load();
    selected_ = settings_.lastDevice;
    vcam_.SetMirror(settings_.mirror);
    pipeline_.SetHardwareDecoding(settings_.hardwareDecode);
    driverOutdated_ = VcamHost::IsInstalled() && !VcamHost::IsCurrent();
    driverInstalled_ = VcamHost::IsInstalled() && !driverOutdated_;
    vcamSupported_ = VcamHost::IsSupported();
    hevcAvailable_ = Decoder::IsCodecAvailable("hevc");
    if (!preview_.Init(device, context)) return false;

    {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::filesystem::path userDir;
        PWSTR local = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) userDir = local;
        CoTaskMemFree(local);
        plugins_.Init(std::filesystem::path(exe).parent_path() / L"plugins", userDir / L"Lenscord" / L"plugins", &settings_.plugins);
        pipeline_.SetPlugins(&plugins_);
        pluginSnapshot_ = plugins_.Snapshot();
        if (std::string capture = plugins_.TakeCaptureResult(); !capture.empty()) {
            pluginMessage_ = capture;
            pluginMessageError_ = capture.rfind("Testbilder gespeichert", 0) != 0;
        }
    }

    pipeline_.Start([this] {
        const std::string key = ActiveKey();
        if (!key.empty()) devices_.RequestKeyframe(key);
    });

    DeviceManager::Callbacks cb;
    cb.onVideo = [this](const std::string& key, net::Packet&& p) {
        if (key == ActiveKey()) pipeline_.PushVideo(std::move(p));
    };
    cb.onStreamStarted = [this](const std::string& key, const DeviceInfo& info) {
        if (key != ActiveKey()) return;
        pipeline_.Reset(info.streamCodec, info.streamWidth, info.streamHeight, info.streamFps);
    };
    cb.onStreamEnded = [this](const std::string& key) {
        if (key != ActiveKey()) return;
        pipeline_.EndStream();
        Post([this] { preview_.Clear(); });
    };
    cb.onDeviceReady = [this](const std::string& key) {
        Post([this, key] {
            if (selected_.empty() || (!FindDevice(selected_) && !FindSourcePlugin(selected_))) selected_ = key;
            const std::string active = ActiveKey();
            if (active == key || (active.empty() && settings_.autoStart)) StartStreaming(key);
        });
    };
    devices_.Start(std::move(cb));
    return true;
}

void App::Shutdown() {
    const std::string active = ActiveKey();
    if (!active.empty()) devices_.StopStream(active);
    devices_.Stop();
    pipeline_.Stop();
    settings_.Save();
}

void App::Post(std::function<void()> fn) {
    std::lock_guard g(postLock_);
    posted_.push_back(std::move(fn));
}

std::string App::ActiveKey() {
    std::lock_guard g(activeLock_);
    return activeKey_;
}

void App::SetActiveKey(const std::string& key) {
    std::lock_guard g(activeLock_);
    activeKey_ = key;
}

const DeviceInfo* App::FindDevice(const std::string& key) const {
    for (const auto& d : snapshot_)
        if (d.key == key) return &d;
    return nullptr;
}

const PluginView* App::FindSourcePlugin(const std::string& key) const {
    if (!IsPluginKey(key)) return nullptr;
    const std::string id = key.substr(7);
    for (const auto& p : pluginSnapshot_)
        if (p.id == id && p.source && p.active) return &p;
    return nullptr;
}

void App::StartPluginSource(const std::string& key) {
    if (!FindSourcePlugin(key)) return;
    const std::string active = ActiveKey();
    if (!active.empty() && active != key && !IsPluginKey(active)) devices_.StopStream(active);
    if (active != key) {
        pipeline_.EndStream();
        preview_.Clear();
    }
    SetActiveKey(key);
    pipeline_.SetPreferredSource(key.substr(7));
    pipeline_.SetSourceAllowed(true);
    settings_.lastDevice = key;
    settings_.Save();
}

int App::AutoBitrate(int w, int h, int fps, const std::string& codec) {
    const double bitsPerPixel = codec == "hevc" ? 0.07 : 0.1;
    const double bps = static_cast<double>(w) * h * fps * bitsPerPixel;
    return static_cast<int>(std::clamp(bps, 4e6, 150e6));
}

StreamConfig App::ResolveConfig(const DeviceInfo& dev, DeviceSettings& ds) const {
    StreamConfig cfg;
    if (dev.cameras.empty()) return cfg;

    const CameraInfo* cam = nullptr;
    for (const auto& c : dev.cameras)
        if (c.id == ds.cameraId) cam = &c;
    if (!cam)
        for (const auto& c : dev.cameras)
            if (c.facing == "back") {
                cam = &c;
                break;
            }
    if (!cam) cam = &dev.cameras.front();
    ds.cameraId = cam->id;

    const CameraMode* mode = nullptr;
    for (const auto& m : cam->modes)
        if (m.width == ds.width && m.height == ds.height) mode = &m;
    if (!mode) {
        for (const auto& m : cam->modes)
            if (m.width * 9 == m.height * 16) {
                mode = &m;
                break;
            }
        if (!mode) mode = &cam->modes.front();
        ds.fps = 0;
    }
    ds.width = mode->width;
    ds.height = mode->height;

    int fps = mode->MaxFps();
    if (ds.fps > 0) {
        for (int f : mode->fps)
            if (f <= ds.fps) {
                fps = f;
                break;
            }
    }
    ds.fps = fps;

    std::string codec = ds.codec;
    const bool deviceHas = std::find(dev.codecs.begin(), dev.codecs.end(), codec) != dev.codecs.end();
    if (!deviceHas || (codec == "hevc" && !hevcAvailable_)) codec = "h264";
    ds.codec = codec;

    cfg.cameraId = cam->id;
    cfg.width = mode->width;
    cfg.height = mode->height;
    cfg.fps = fps;
    cfg.codec = codec;
    cfg.bitrate = ds.autoBitrate ? AutoBitrate(cfg.width, cfg.height, cfg.fps, codec)
                                 : std::clamp(ds.bitrateMbps, 1, 400) * 1'000'000;
    return cfg;
}

void App::StartStreaming(const std::string& key) {
    const DeviceInfo* dev = FindDevice(key);
    if (!dev) {
        snapshot_ = devices_.Snapshot();
        dev = FindDevice(key);
    }
    if (!dev || (dev->state != DeviceState::Ready && dev->state != DeviceState::Streaming) || dev->cameras.empty())
        return;

    const std::string active = ActiveKey();
    if (!active.empty() && active != key) {
        if (!IsPluginKey(active)) devices_.StopStream(active);
        pipeline_.EndStream();
        preview_.Clear();
    }
    DeviceSettings& ds = settings_.devices[key];
    currentConfig_ = ResolveConfig(*dev, ds);
    SetActiveKey(key);
    devices_.StartStream(key, currentConfig_);
    settings_.lastDevice = key;
    settings_.Save();
}

void App::StopStreaming() {
    const std::string active = ActiveKey();
    if (active.empty()) return;
    if (!IsPluginKey(active)) devices_.StopStream(active);
    SetActiveKey("");
    pipeline_.SetPreferredSource("");
    pipeline_.EndStream();
    preview_.Clear();
}

void App::RestartIfActive(const std::string& key) {
    settings_.Save();
    if (ActiveKey() == key) StartStreaming(key);
}

void App::UpdateVcamFormats() {
    std::vector<VcamMode> modes;
    auto add = [&](int w, int h, int fps) {
        if (w <= 0 || h <= 0 || fps <= 0) return;
        VcamMode m{w & ~1, h & ~1, fps};
        if (std::find(modes.begin(), modes.end(), m) == modes.end()) modes.push_back(m);
    };

    std::vector<VcamMode> rest;
    const std::string active = ActiveKey();
    if (const DeviceInfo* dev = FindDevice(active)) {
        if (dev->state == DeviceState::Streaming) add(dev->streamWidth, dev->streamHeight, dev->streamFps);
        for (const auto& cam : dev->cameras) {
            if (cam.id != currentConfig_.cameraId) continue;
            for (const auto& m : cam.modes) {
                rest.push_back({m.width, m.height, m.MaxFps()});
                if (m.MaxFps() > 30) rest.push_back({m.width, m.height, 30});
            }
        }
    }
    const int standard[][2] = {{3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720}, {960, 540}, {640, 360}, {640, 480}};
    for (auto& s : standard) {
        rest.push_back({s[0], s[1], 60});
        rest.push_back({s[0], s[1], 30});
    }
    std::stable_sort(rest.begin(), rest.end(), [](const VcamMode& a, const VcamMode& b) {
        const long long pa = 1LL * a.width * a.height, pb = 1LL * b.width * b.height;
        if (pa != pb) return pa > pb;
        return a.fps > b.fps;
    });
    for (auto& m : rest) add(m.width, m.height, m.fps);
    if (modes.size() > 64) modes.resize(64);
    vcam_.SetFormats(modes);
}

void App::FollowConsumerFormat() {
    if (!settings_.followApp || !consumer_.active) return;
    if (consumer_.width == followed_.width && consumer_.height == followed_.height && consumer_.fps == followed_.fps) return;
    followed_ = consumer_;

    const std::string key = ActiveKey();
    const DeviceInfo* dev = FindDevice(key);
    if (!dev) return;
    DeviceSettings& ds = settings_.devices[key];
    const CameraInfo* cam = nullptr;
    for (const auto& c : dev->cameras)
        if (c.id == ds.cameraId) cam = &c;
    if (!cam) return;

    const CameraMode* best = nullptr;
    for (const auto& m : cam->modes) {
        if (m.width < consumer_.width || m.height < consumer_.height || m.MaxFps() < consumer_.fps) continue;
        if (!best || 1LL * m.width * m.height < 1LL * best->width * best->height) best = &m;
    }
    if (!best) best = &cam->modes.front();
    int fps = best->MaxFps();
    for (int f : best->fps)
        if (f >= consumer_.fps) fps = f;
    if (ds.width == best->width && ds.height == best->height && ds.fps == fps) return;
    ds.width = best->width;
    ds.height = best->height;
    ds.fps = fps;
    RestartIfActive(key);
}

void App::Tick() {
    std::vector<std::function<void()>> posted;
    {
        std::lock_guard g(postLock_);
        posted.swap(posted_);
    }
    snapshot_ = devices_.Snapshot();
    for (auto& fn : posted) fn();
    {
        const std::string active = ActiveKey();
        if (IsPluginKey(active) && !FindSourcePlugin(active)) {
            SetActiveKey("");
            preview_.Clear();
        }
        const std::string current = ActiveKey();
        const DeviceInfo* streaming = FindDevice(current);
        pipeline_.SetPreferredSource(IsPluginKey(current) ? current.substr(7) : std::string());
        pipeline_.SetSourceAllowed(IsPluginKey(current) || !(streaming && streaming->state == DeviceState::Streaming));
    }

    if (!FindDevice(selected_) && !FindSourcePlugin(selected_)) {
        if (!snapshot_.empty()) {
            selected_ = snapshot_.front().key;
        } else {
            for (const auto& p : pluginSnapshot_)
                if (p.source && p.active) {
                    selected_ = "plugin:" + p.id;
                    break;
                }
        }
    }

    if (pipeline_.TakePreview(previewFrame_, previewSeq_)) {
        preview_.Upload(previewFrame_);
        lastFrameTime_ = std::chrono::steady_clock::now();
    }

    const auto now = std::chrono::steady_clock::now();
    if (now >= nextSlowTick_) {
        nextSlowTick_ = now + std::chrono::milliseconds(250);
        driverOutdated_ = VcamHost::IsInstalled() && !VcamHost::IsCurrent();
        driverInstalled_ = VcamHost::IsInstalled() && !driverOutdated_;
        UpdateVcamFormats();
        vcam_.Update();
        consumer_ = vcam_.Consumer();
        if (!consumer_.active) followed_ = {};
        FollowConsumerFormat();
        stats_ = pipeline_.Stats();
        pluginSnapshot_ = plugins_.Snapshot();
        if (std::string capture = plugins_.TakeCaptureResult(); !capture.empty()) {
            pluginMessage_ = capture;
            pluginMessageError_ = capture.rfind("Testbilder gespeichert", 0) != 0;
        }
    }
}

}
