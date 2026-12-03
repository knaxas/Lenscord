#pragma once
#include <windows.h>

#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "decoder.h"
#include "lenscord_plugin.h"
#include "settings.h"

namespace lenscord {

struct PluginParamView {
    std::string id;
    std::string label;
    std::string description;
    LcParamType type = LC_PARAM_FLOAT;
    float minValue = 0, maxValue = 1;
    float value = 0;
    float defaultValue = 0;
    std::string text;
    std::string format;
    std::vector<std::string> choices;
};

struct PluginView {
    std::string id;
    std::string name;
    std::string version;
    std::string author;
    std::string description;
    std::filesystem::path dir;
    bool bundled = false;
    bool loaded = false;
    bool enabled = false;
    bool active = false;
    bool source = false;
    int sourceState = 0;
    std::string error;
    std::string status;
    std::string lastLog;
    double avgMs = 0;
    std::vector<PluginParamView> params;
};

class PluginManager {
public:
    ~PluginManager();

    void Init(const std::filesystem::path& bundledDir, const std::filesystem::path& userDir,
              std::map<std::string, PluginSettings>* settings);
    void Rescan();
    void Process(Nv12Frame& frame);

    std::vector<PluginView> Snapshot();
    void SetEnabled(const std::string& id, bool enabled);
    void SetParam(const std::string& id, const std::string& paramId, float value);
    void ResetParams(const std::string& id);
    void SetText(const std::string& id, const std::string& paramId, const std::string& value);
    bool PollSource(Nv12Frame& out, std::string& name, const std::string& onlyId, bool read);
    bool InstallFromZip(const std::filesystem::path& zip, std::string& message);
    bool Uninstall(const std::string& id, std::string& message);
    const std::filesystem::path& UserDir() const { return userDir_; }
    void RequestCapture(const std::filesystem::path& dir);
    std::string TakeCaptureResult();

private:
    struct Plugin {
        std::string id, name, version, author, description, library;
        std::filesystem::path dir;
        std::string dirUtf8;
        bool bundled = false;
        HMODULE module = nullptr;
        const LcPluginApi* api = nullptr;
        void* instance = nullptr;
        bool enabled = false;
        std::string error;
        std::string status;
        std::string lastLog;
        double avgMs = 0;
        int sourceState = 0;
        std::vector<float> values;
        std::vector<std::string> texts;
        LcHost host{};
    };

    void UnloadAll();
    void Unload(Plugin& p);
    bool LoadModule(Plugin& p);
    bool EnsureInstance(Plugin& p);
    void ApplyParams(Plugin& p);
    void DiscoverIn(const std::filesystem::path& dir, bool bundled, std::map<std::string, std::unique_ptr<Plugin>>& found);
    Plugin* Find(const std::string& id);
    PluginSettings& SettingsFor(const std::string& id);
    static void LogThunk(void* ctx, LcLogLevel level, const char* message);

    std::recursive_mutex lock_;
    std::filesystem::path bundledDir_;
    std::filesystem::path userDir_;
    std::map<std::string, PluginSettings>* settings_ = nullptr;
    std::vector<std::unique_ptr<Plugin>> plugins_;
    std::atomic<bool> captureRequested_{false};
    std::filesystem::path captureDir_;
    std::mutex captureLock_;
    std::string captureResult_;
};

}
