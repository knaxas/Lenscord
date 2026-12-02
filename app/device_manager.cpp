#include "device_manager.h"

#include <algorithm>
#include <nlohmann/json.hpp>

#include "adb.h"
#include "usbmux.h"

using json = nlohmann::json;

namespace lenscord {

const char* StateText(DeviceState s) {
    switch (s) {
        case DeviceState::Detected: return "Verbinde...";
        case DeviceState::NeedsApp: return "Lenscord-App auf dem Gerät öffnen";
        case DeviceState::Unauthorized: return "USB-Debugging am Gerät erlauben";
        case DeviceState::Ready: return "Verbunden";
        case DeviceState::Streaming: return "Überträgt";
    }
    return "";
}

void DeviceManager::Start(Callbacks cb) {
    cb_ = std::move(cb);
    quit_ = false;
    discovery_ = std::thread([this] { DiscoveryLoop(); });
}

void DeviceManager::Stop() {
    quit_ = true;
    if (discovery_.joinable()) discovery_.join();
    std::vector<std::unique_ptr<Entry>> entries;
    {
        std::lock_guard g(lock_);
        for (auto& [k, e] : devices_) entries.push_back(std::move(e));
        devices_.clear();
    }
    for (auto& e : entries) {
        if (e->conn) e->conn->Shutdown();
        if (e->reader.joinable()) e->reader.join();
    }
}

std::vector<DeviceInfo> DeviceManager::Snapshot() {
    std::lock_guard g(lock_);
    std::vector<DeviceInfo> out;
    for (auto& [k, e] : devices_) out.push_back(e->info);
    return out;
}

void DeviceManager::DiscoveryLoop() {
    while (!quit_) {
        std::vector<usbmux::Device> ios;
        usbmuxAvailable_ = usbmux::ListDevices(ios);

        std::vector<adb::Device> android;
        bool adbOk = adb::EnsureServer() && adb::ListDevices(android);
        adbAvailable_ = adbOk;

        std::sort(ios.begin(), ios.end(), [](const usbmux::Device& a, const usbmux::Device& b) {
            return (a.connection == "USB") > (b.connection == "USB");
        });

        std::vector<std::unique_ptr<Entry>> removed;
        std::vector<std::string> toConnect;
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard g(lock_);
            for (auto& [k, e] : devices_) e->present = false;

            for (const auto& d : ios) {
                const std::string key = "ios:" + d.serial;
                auto& e = devices_[key];
                if (!e) {
                    e = std::make_unique<Entry>();
                    e->info.key = key;
                    e->info.platform = "ios";
                    e->info.name = "iPhone / iPad";
                } else if (e->present) {
                    continue;
                }
                e->present = true;
                e->muxId = d.id;
            }
            for (const auto& d : android) {
                const std::string key = "android:" + d.serial;
                auto& e = devices_[key];
                if (!e) {
                    e = std::make_unique<Entry>();
                    e->info.key = key;
                    e->info.platform = "android";
                    e->info.name = d.model.empty() ? "Android-Gerät" : d.model;
                }
                e->present = true;
                if (d.state != "device") {
                    e->info.state = DeviceState::Unauthorized;
                    e->info.message = d.state == "unauthorized" ? "" : "Status: " + d.state;
                } else if (e->info.state == DeviceState::Unauthorized) {
                    e->info.state = DeviceState::Detected;
                    e->info.message.clear();
                }
            }

            static const bool direct = GetEnvironmentVariableA("LENSCORD_DIRECT", nullptr, 0) > 0;
            if (direct) {
                auto& e = devices_["direct:127.0.0.1"];
                if (!e) {
                    e = std::make_unique<Entry>();
                    e->info.key = "direct:127.0.0.1";
                    e->info.platform = "direct";
                    e->info.name = "Lokaler Test";
                }
                e->present = true;
            }

            for (auto it = devices_.begin(); it != devices_.end();) {
                if (!it->second->present) {
                    removed.push_back(std::move(it->second));
                    it = devices_.erase(it);
                } else {
                    Entry& e = *it->second;
                    if (!e.conn && e.info.state != DeviceState::Unauthorized && now >= e.nextAttempt)
                        toConnect.push_back(it->first);
                    ++it;
                }
            }
        }

        for (auto& e : removed) {
            if (e->conn) e->conn->Shutdown();
            if (e->reader.joinable()) e->reader.join();
        }
        for (const auto& key : toConnect) {
            if (quit_) break;
            TryConnect(key);
        }

        for (int i = 0; i < 10 && !quit_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

void DeviceManager::TryConnect(const std::string& key) {
    std::string platform;
    int muxId = 0;
    std::thread oldReader;
    {
        std::lock_guard g(lock_);
        auto it = devices_.find(key);
        if (it == devices_.end() || it->second->conn) return;
        platform = it->second->info.platform;
        muxId = it->second->muxId;
        oldReader = std::move(it->second->reader);
    }
    if (oldReader.joinable()) oldReader.join();

    SOCKET s = INVALID_SOCKET;
    if (platform == "ios") {
        s = usbmux::Connect(muxId, proto::kDevicePort);
    } else if (platform == "direct") {
        s = net::ConnectTcp("127.0.0.1", proto::kDevicePort, 300);
    } else {
        s = adb::Connect(key.substr(std::string("android:").size()), proto::kDevicePort);
    }

    auto fail = [&] {
        std::lock_guard g(lock_);
        auto it = devices_.find(key);
        if (it == devices_.end()) return;
        it->second->info.state = DeviceState::NeedsApp;
        it->second->nextAttempt = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    };
    if (s == INVALID_SOCKET) return fail();

    auto conn = std::make_shared<net::Connection>(s);
    net::SetRecvTimeout(s, 3000);
    net::Packet hello;
    if (!conn->Read(hello) || hello.type != proto::Type::Hello) return fail();
    net::SetRecvTimeout(s, 0);

    {
        std::lock_guard g(lock_);
        auto it = devices_.find(key);
        if (it == devices_.end()) return;
        Entry& e = *it->second;
        ApplyHello(e.info, hello.payload);
        e.info.state = DeviceState::Ready;
        e.info.message.clear();
        e.conn = conn;
        e.reader = std::thread([this, key, conn] { ReaderLoop(key, conn); });
    }
    if (cb_.onDeviceReady) cb_.onDeviceReady(key);
}

void DeviceManager::ApplyHello(DeviceInfo& info, const std::vector<uint8_t>& payload) {
    json j = json::parse(payload.begin(), payload.end(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;
    info.name = j.value("name", info.name);
    info.model = j.value("model", std::string());
    info.codecs.clear();
    if (j.contains("codecs") && j["codecs"].is_array())
        for (auto& c : j["codecs"])
            if (c.is_string()) info.codecs.push_back(c.get<std::string>());
    if (info.codecs.empty()) info.codecs.push_back("h264");

    info.cameras.clear();
    if (j.contains("cameras") && j["cameras"].is_array()) {
        for (auto& c : j["cameras"]) {
            CameraInfo cam;
            cam.id = c.value("id", std::string());
            cam.name = c.value("name", cam.id);
            cam.facing = c.value("facing", std::string("back"));
            cam.maxZoom = c.value("maxZoom", 1.0);
            cam.torch = c.value("torch", false);
            if (c.contains("modes") && c["modes"].is_array()) {
                for (auto& m : c["modes"]) {
                    CameraMode mode;
                    mode.width = m.value("w", 0);
                    mode.height = m.value("h", 0);
                    if (m.contains("fps") && m["fps"].is_array())
                        for (auto& f : m["fps"])
                            if (f.is_number_integer()) mode.fps.push_back(f.get<int>());
                    std::sort(mode.fps.begin(), mode.fps.end(), std::greater<>());
                    mode.fps.erase(std::unique(mode.fps.begin(), mode.fps.end()), mode.fps.end());
                    if (mode.width > 0 && mode.height > 0 && !mode.fps.empty()) cam.modes.push_back(mode);
                }
            }
            std::sort(cam.modes.begin(), cam.modes.end(), [](const CameraMode& a, const CameraMode& b) {
                const long long pa = 1LL * a.width * a.height, pb = 1LL * b.width * b.height;
                if (pa != pb) return pa > pb;
                return a.MaxFps() > b.MaxFps();
            });
            if (!cam.id.empty() && !cam.modes.empty()) info.cameras.push_back(std::move(cam));
        }
    }
}

void DeviceManager::ReaderLoop(std::string key, std::shared_ptr<net::Connection> conn) {
    net::Packet p;
    while (!quit_ && conn->Read(p)) {
        switch (p.type) {
            case proto::Type::Video:
                if (cb_.onVideo) cb_.onVideo(key, std::move(p));
                p = net::Packet{};
                break;
            case proto::Type::Status: {
                json j = json::parse(p.payload.begin(), p.payload.end(), nullptr, false);
                if (j.is_discarded() || !j.is_object()) break;
                const std::string state = j.value("state", std::string());
                DeviceInfo copy;
                {
                    std::lock_guard g(lock_);
                    auto it = devices_.find(key);
                    if (it == devices_.end()) break;
                    DeviceInfo& info = it->second->info;
                    info.message = j.value("message", std::string());
                    if (state == "streaming") {
                        info.state = DeviceState::Streaming;
                        info.streamWidth = j.value("width", 0);
                        info.streamHeight = j.value("height", 0);
                        info.streamFps = j.value("fps", 0);
                        info.streamBitrate = j.value("bitrate", 0);
                        info.streamCodec = j.value("codec", std::string("h264"));
                    } else {
                        info.state = DeviceState::Ready;
                        info.streamWidth = info.streamHeight = info.streamFps = 0;
                    }
                    copy = info;
                }
                if (state == "streaming") {
                    if (cb_.onStreamStarted) cb_.onStreamStarted(key, copy);
                } else if (cb_.onStreamEnded) {
                    cb_.onStreamEnded(key);
                }
                break;
            }
            case proto::Type::Hello: {
                std::lock_guard g(lock_);
                auto it = devices_.find(key);
                if (it != devices_.end()) ApplyHello(it->second->info, p.payload);
                break;
            }
            default:
                break;
        }
    }
    {
        std::lock_guard g(lock_);
        auto it = devices_.find(key);
        if (it != devices_.end() && it->second->conn == conn) {
            it->second->conn.reset();
            it->second->info.state = DeviceState::Detected;
            it->second->info.streamWidth = it->second->info.streamHeight = it->second->info.streamFps = 0;
            it->second->nextAttempt = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        }
    }
    conn->Close();
    if (cb_.onStreamEnded) cb_.onStreamEnded(key);
}

std::shared_ptr<net::Connection> DeviceManager::ConnectionFor(const std::string& key) {
    std::lock_guard g(lock_);
    auto it = devices_.find(key);
    return it == devices_.end() ? nullptr : it->second->conn;
}

bool DeviceManager::StartStream(const std::string& key, const StreamConfig& cfg) {
    auto conn = ConnectionFor(key);
    if (!conn) return false;
    json j = {{"camera", cfg.cameraId}, {"width", cfg.width},  {"height", cfg.height},
              {"fps", cfg.fps},         {"codec", cfg.codec}, {"bitrate", cfg.bitrate}};
    return conn->WriteJson(proto::Type::Start, j.dump());
}

bool DeviceManager::StopStream(const std::string& key) {
    auto conn = ConnectionFor(key);
    return conn && conn->Write(proto::Type::Stop, 0, nullptr, 0);
}

bool DeviceManager::SendControl(const std::string& key, const std::string& jsonText) {
    auto conn = ConnectionFor(key);
    return conn && conn->WriteJson(proto::Type::Control, jsonText);
}

bool DeviceManager::RequestKeyframe(const std::string& key) {
    auto conn = ConnectionFor(key);
    return conn && conn->Write(proto::Type::KeyframeRequest, 0, nullptr, 0);
}

}
