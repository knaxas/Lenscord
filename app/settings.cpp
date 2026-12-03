#include "settings.h"

#include <windows.h>
#include <shlobj.h>

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

namespace lenscord {
namespace {

std::filesystem::path SettingsPath() {
    PWSTR appData = nullptr;
    std::filesystem::path p;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData))) p = appData;
    CoTaskMemFree(appData);
    return p / L"Lenscord" / L"settings.json";
}

}

void Settings::Load() {
    std::ifstream f(SettingsPath());
    if (!f) return;
    auto j = nlohmann::json::parse(f, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return;
    mirror = j.value("mirror", mirror);
    followApp = j.value("followApp", followApp);
    hardwareDecode = j.value("hardwareDecode", hardwareDecode);
    autoStart = j.value("autoStart", autoStart);
    lastDevice = j.value("lastDevice", lastDevice);
    if (j.contains("devices") && j["devices"].is_object()) {
        for (auto& [key, d] : j["devices"].items()) {
            DeviceSettings s;
            s.cameraId = d.value("cameraId", s.cameraId);
            s.width = d.value("width", s.width);
            s.height = d.value("height", s.height);
            s.fps = d.value("fps", s.fps);
            s.codec = d.value("codec", s.codec);
            s.autoBitrate = d.value("autoBitrate", s.autoBitrate);
            s.bitrateMbps = d.value("bitrateMbps", s.bitrateMbps);
            devices[key] = s;
        }
    }
    if (j.contains("plugins") && j["plugins"].is_object()) {
        for (auto& [id, p] : j["plugins"].items()) {
            if (!p.is_object()) continue;
            PluginSettings s;
            s.enabled = p.value("enabled", false);
            if (p.contains("params") && p["params"].is_object())
                for (auto& [pid, v] : p["params"].items())
                    if (v.is_number()) s.params[pid] = v.get<float>();
            if (p.contains("texts") && p["texts"].is_object())
                for (auto& [tid, v] : p["texts"].items())
                    if (v.is_string()) s.texts[tid] = v.get<std::string>();
            plugins[id] = s;
        }
    }
}

void Settings::Save() const {
    nlohmann::json j;
    j["mirror"] = mirror;
    j["followApp"] = followApp;
    j["hardwareDecode"] = hardwareDecode;
    j["autoStart"] = autoStart;
    j["lastDevice"] = lastDevice;
    for (auto& [key, s] : devices) {
        j["devices"][key] = {{"cameraId", s.cameraId}, {"width", s.width},       {"height", s.height},
                             {"fps", s.fps},           {"codec", s.codec},       {"autoBitrate", s.autoBitrate},
                             {"bitrateMbps", s.bitrateMbps}};
    }
    j["plugins"] = nlohmann::json::object();
    for (auto& [id, p] : plugins) {
        nlohmann::json params = nlohmann::json::object();
        for (auto& [pid, v] : p.params) params[pid] = v;
        nlohmann::json texts = nlohmann::json::object();
        for (auto& [tid, v] : p.texts) texts[tid] = v;
        j["plugins"][id] = {{"enabled", p.enabled}, {"params", params}, {"texts", texts}};
    }
    auto path = SettingsPath();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::trunc);
    f << j.dump(2);
}

}
