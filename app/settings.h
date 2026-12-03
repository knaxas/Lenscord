#pragma once
#include <map>
#include <string>

namespace lenscord {

struct DeviceSettings {
    std::string cameraId;
    int width = 0;
    int height = 0;
    int fps = 0;
    std::string codec = "h264";
    bool autoBitrate = true;
    int bitrateMbps = 40;
};

struct PluginSettings {
    bool enabled = false;
    std::map<std::string, float> params;
    std::map<std::string, std::string> texts;
};

struct Settings {
    std::map<std::string, DeviceSettings> devices;
    bool mirror = false;
    bool followApp = false;
    bool hardwareDecode = true;
    bool autoStart = true;
    std::string lastDevice;
    std::map<std::string, PluginSettings> plugins;

    void Load();
    void Save() const;
};

}
