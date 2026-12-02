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
    auto path = SettingsPath();
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::trunc);
    f << j.dump(2);
}

}
