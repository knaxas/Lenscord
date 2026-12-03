#include "plugin_manager.h"

#include <wincodec.h>

#include <algorithm>
#include <chrono>
#include <thread>
#include <fstream>
#include <nlohmann/json.hpp>
#include <regex>

namespace fs = std::filesystem;

namespace lenscord {
namespace {

constexpr wchar_t kRemoveMarker[] = L".lenscord-remove";

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring FromUtf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool ValidId(const std::string& id) {
    static const std::regex re("^[a-z0-9][a-z0-9._-]{0,63}$");
    return std::regex_match(id, re);
}

int SafeProcess(const LcPluginApi* api, void* instance, LcFrame* frame, int32_t* result) {
    __try {
        *result = api->process(instance, frame);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int SafeCreate(const LcPluginApi* api, const LcHost* host, void** instance) {
    __try {
        *instance = api->create(host);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *instance = nullptr;
        return 0;
    }
}

int SafeDestroy(const LcPluginApi* api, void* instance) {
    __try {
        if (api->destroy) api->destroy(instance);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int SafeSetParam(const LcPluginApi* api, void* instance, const char* id, float value) {
    __try {
        if (api->set_param) api->set_param(instance, id, value);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int SafeSetText(const LcPluginApi* api, void* instance, const char* id, const char* value) {
    __try {
        if (api->api_version >= 2 && api->set_text) api->set_text(instance, id, value);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int SafeSourceSize(const LcPluginApi* api, void* instance, int32_t* w, int32_t* h, int32_t* active) {
    __try {
        *active = api->source_size(instance, w, h);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int SafeSourceRead(const LcPluginApi* api, void* instance, LcFrame* f, int32_t* got) {
    __try {
        *got = api->source_read(instance, f);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int SafeGetText(const LcPluginApi* api, void* instance, const char* id, const char** text) {
    __try {
        *text = api->api_version >= 2 && api->get_text ? api->get_text(instance, id) : nullptr;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *text = nullptr;
        return 0;
    }
}

int SafeStatus(const LcPluginApi* api, void* instance, const char** text) {
    __try {
        *text = api->status ? api->status(instance) : nullptr;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *text = nullptr;
        return 0;
    }
}

bool SaveNv12Png(const Nv12Frame& f, const fs::path& path) {
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    std::vector<uint8_t> bgra(static_cast<size_t>(f.width) * f.height * 4);
    const uint8_t* uvBase = f.data.data() + static_cast<size_t>(f.width) * f.height;
    for (int y = 0; y < f.height; ++y)
        for (int x = 0; x < f.width; ++x) {
            const float yy = (f.data[static_cast<size_t>(y) * f.width + x] - 16) / 219.0f;
            const uint8_t* uv = uvBase + static_cast<size_t>(y / 2) * f.width + (x / 2) * 2;
            const float cb = (uv[0] - 128) / 224.0f, cr = (uv[1] - 128) / 224.0f;
            auto c8 = [](float v) { return static_cast<uint8_t>(std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f)); };
            uint8_t* p = &bgra[(static_cast<size_t>(y) * f.width + x) * 4];
            p[0] = c8(yy + 1.8556f * cb);
            p[1] = c8(yy - 0.1873f * cb - 0.4681f * cr);
            p[2] = c8(yy + 1.5748f * cr);
            p[3] = 255;
        }
    bool ok = false;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* enc = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    if (SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
        SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(f.width, f.height))) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        frame->SetPixelFormat(&fmt);
        ok = SUCCEEDED(frame->WritePixels(f.height, f.width * 4, static_cast<UINT>(bgra.size()), bgra.data())) &&
             SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
    }
    if (frame) frame->Release();
    if (enc) enc->Release();
    if (stream) stream->Release();
    wic->Release();
    return ok;
}

bool RunHidden(std::wstring cmd) {
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

}

PluginManager::~PluginManager() { UnloadAll(); }

void PluginManager::Init(const fs::path& bundledDir, const fs::path& userDir,
                         std::map<std::string, PluginSettings>* settings) {
    std::lock_guard g(lock_);
    bundledDir_ = bundledDir;
    userDir_ = userDir;
    settings_ = settings;
    std::error_code ec;
    fs::create_directories(userDir_, ec);
    Rescan();
}

PluginSettings& PluginManager::SettingsFor(const std::string& id) { return (*settings_)[id]; }

void PluginManager::LogThunk(void* ctx, LcLogLevel level, const char* message) {
    if (!ctx || !message) return;
    auto* p = static_cast<Plugin*>(ctx);
    p->lastLog = message;
    std::string line = "[Lenscord plugin " + p->id + "] " + message + "\n";
    OutputDebugStringW(FromUtf8(line).c_str());
    (void)level;
}

void PluginManager::DiscoverIn(const fs::path& dir, bool bundled, std::map<std::string, std::unique_ptr<Plugin>>& found) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_directory(ec)) continue;
        const fs::path pdir = entry.path();
        if (fs::exists(pdir / kRemoveMarker, ec)) {
            fs::remove_all(pdir, ec);
            continue;
        }
        std::ifstream f(pdir / L"plugin.json");
        if (!f) continue;
        auto j = nlohmann::json::parse(f, nullptr, false);
        if (j.is_discarded() || !j.is_object()) continue;
        auto p = std::make_unique<Plugin>();
        p->id = j.value("id", std::string());
        if (!ValidId(p->id)) continue;
        p->name = j.value("name", p->id);
        p->version = j.value("version", std::string("?"));
        p->author = j.value("author", std::string());
        p->description = j.value("description", std::string());
        p->library = j.value("library", std::string());
        p->dir = pdir;
        p->dirUtf8 = ToUtf8(pdir.wstring());
        p->bundled = bundled;
        const int apiVersion = j.value("apiVersion", 0);
        if (apiVersion < 1 || apiVersion > LC_API_VERSION) p->error = "Plugin ist für eine andere Lenscord-Version gebaut.";
        if (p->library.empty() || p->library.find("..") != std::string::npos) p->error = "plugin.json: \"library\" fehlt.";
        found[p->id] = std::move(p);
    }
}

bool PluginManager::LoadModule(Plugin& p) {
    if (p.module) return true;
    if (!p.error.empty()) return false;
    const fs::path dll = p.dir / FromUtf8(p.library);
    p.module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!p.module) {
        p.error = "DLL konnte nicht geladen werden (Fehler " + std::to_string(GetLastError()) + ").";
        return false;
    }
    using GetApi = const LcPluginApi* (*)();
    auto get = reinterpret_cast<GetApi>(GetProcAddress(p.module, "lenscord_plugin_get_api"));
    p.api = get ? get() : nullptr;
    if (!p.api || p.api->api_version < 1 || p.api->api_version > LC_API_VERSION || !p.api->create || !p.api->process) {
        p.error = "Die DLL ist kein gültiges Lenscord-Plugin.";
        FreeLibrary(p.module);
        p.module = nullptr;
        p.api = nullptr;
        return false;
    }
    const PluginSettings& s = SettingsFor(p.id);
    p.values.assign(std::max(0, p.api->param_count), 0.0f);
    p.texts.assign(std::max(0, p.api->param_count), std::string());
    for (int i = 0; i < p.api->param_count; ++i) {
        const LcParam& def = p.api->params[i];
        auto it = s.params.find(def.id ? def.id : "");
        float v = it != s.params.end() ? it->second : def.default_value;
        p.values[i] = std::clamp(v, std::min(def.min_value, def.max_value), std::max(def.min_value, def.max_value));
        auto t = s.texts.find(def.id ? def.id : "");
        if (t != s.texts.end()) p.texts[i] = t->second;
    }
    return true;
}

bool PluginManager::EnsureInstance(Plugin& p) {
    if (p.instance) return true;
    if (!LoadModule(p)) return false;
    p.host.api_version = LC_API_VERSION;
    p.host.plugin_dir = p.dirUtf8.c_str();
    p.host.host_context = &p;
    p.host.log = &PluginManager::LogThunk;
    void* inst = nullptr;
    if (!SafeCreate(p.api, &p.host, &inst)) {
        p.error = "Plugin ist beim Starten abgestürzt.";
        return false;
    }
    if (!inst) {
        p.error = p.lastLog.empty() ? "Plugin konnte nicht gestartet werden." : p.lastLog;
        return false;
    }
    p.instance = inst;
    ApplyParams(p);
    return true;
}

void PluginManager::ApplyParams(Plugin& p) {
    if (!p.instance) return;
    for (int i = 0; i < p.api->param_count; ++i) {
        if (p.api->params[i].type == LC_PARAM_FILE) {
            if (!SafeSetText(p.api, p.instance, p.api->params[i].id, p.texts[i].c_str())) {
                p.error = "Plugin ist abgestürzt und wurde deaktiviert.";
                p.enabled = false;
                return;
            }
            continue;
        }
        if (!SafeSetParam(p.api, p.instance, p.api->params[i].id, p.values[i])) {
            p.error = "Plugin ist abgestürzt und wurde deaktiviert.";
            p.enabled = false;
            return;
        }
    }
}

void PluginManager::Unload(Plugin& p) {
    if (p.instance) SafeDestroy(p.api, p.instance);
    p.instance = nullptr;
    if (p.module) FreeLibrary(p.module);
    p.module = nullptr;
    p.api = nullptr;
}

void PluginManager::UnloadAll() {
    std::lock_guard g(lock_);
    for (auto& p : plugins_) Unload(*p);
    plugins_.clear();
}

void PluginManager::Rescan() {
    std::lock_guard g(lock_);
    UnloadAll();
    std::map<std::string, std::unique_ptr<Plugin>> found;
    DiscoverIn(bundledDir_, true, found);
    DiscoverIn(userDir_, false, found);
    for (auto& [id, p] : found) {
        LoadModule(*p);
        p->enabled = SettingsFor(id).enabled && p->error.empty();
        if (p->enabled && !EnsureInstance(*p)) p->enabled = false;
        plugins_.push_back(std::move(p));
    }
    std::sort(plugins_.begin(), plugins_.end(), [](const auto& a, const auto& b) { return a->name < b->name; });
}

PluginManager::Plugin* PluginManager::Find(const std::string& id) {
    for (auto& p : plugins_)
        if (p->id == id) return p.get();
    return nullptr;
}

void PluginManager::Process(Nv12Frame& frame) {
    std::lock_guard g(lock_);
    if (frame.width <= 0 || frame.height <= 0) return;
    LcFrame f{};
    f.width = frame.width;
    f.height = frame.height;
    f.y = frame.data.data();
    f.y_stride = frame.width;
    f.uv = frame.data.data() + static_cast<size_t>(frame.width) * frame.height;
    f.uv_stride = frame.width;
    f.timestamp_us = frame.ptsUs;
    const bool capture = captureRequested_.exchange(false);
    Nv12Frame before;
    if (capture) before = frame;
    for (auto& p : plugins_) {
        if (!p->enabled || !p->instance) continue;
        const auto t0 = std::chrono::steady_clock::now();
        int32_t result = 0;
        if (!SafeProcess(p->api, p->instance, &f, &result)) {
            p->error = "Plugin ist abgestürzt und wurde deaktiviert.";
            p->enabled = false;
            continue;
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        p->avgMs = p->avgMs <= 0 ? ms : p->avgMs * 0.9 + ms * 0.1;
        const char* status = nullptr;
        if (SafeStatus(p->api, p->instance, &status)) p->status = status ? status : "";
    }
    if (capture) {
        std::string info;
        for (auto& p : plugins_) {
            info += p->id + " v" + p->version + (p->enabled ? " aktiv" : " aus") + "  status=\"" + p->status + "\"\n";
            if (!p->api) continue;
            for (int i = 0; i < p->api->param_count; ++i)
                info += "  " + std::string(p->api->params[i].id) + " = " + std::to_string(p->values[i]) + "\n";
        }
        auto after = std::make_shared<Nv12Frame>(frame);
        auto orig = std::make_shared<Nv12Frame>(std::move(before));
        const fs::path dir = captureDir_;
        std::thread([this, after, orig, dir, info] {
            CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            std::error_code ec;
            fs::create_directories(dir, ec);
            SYSTEMTIME t;
            GetLocalTime(&t);
            wchar_t stamp[64];
            swprintf_s(stamp, L"%04d%02d%02d-%02d%02d%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            const bool ok = SaveNv12Png(*orig, dir / (std::wstring(stamp) + L"-ohne-plugins.png")) &&
                            SaveNv12Png(*after, dir / (std::wstring(stamp) + L"-mit-plugins.png"));
            std::ofstream(dir / (std::wstring(stamp) + L"-einstellungen.txt")) << info;
            CoUninitialize();
            std::lock_guard g(captureLock_);
            captureResult_ = ok ? "Testbilder gespeichert in " + ToUtf8(dir.wstring()) : "Testbilder konnten nicht gespeichert werden.";
        }).detach();
    }
}

void PluginManager::RequestCapture(const fs::path& dir) {
    {
        std::lock_guard g(lock_);
        captureDir_ = dir;
    }
    captureRequested_ = true;
}

std::string PluginManager::TakeCaptureResult() {
    std::lock_guard g(captureLock_);
    std::string r;
    r.swap(captureResult_);
    return r;
}

std::vector<PluginView> PluginManager::Snapshot() {
    std::lock_guard g(lock_);
    std::vector<PluginView> out;
    for (auto& p : plugins_) {
        if (!p->enabled && SettingsFor(p->id).enabled && !p->error.empty()) SettingsFor(p->id).enabled = false;
        PluginView v;
        v.id = p->id;
        v.name = p->name;
        v.version = p->version;
        v.author = p->author;
        v.description = p->description;
        v.dir = p->dir;
        v.bundled = p->bundled;
        v.loaded = p->module != nullptr;
        v.enabled = p->enabled;
        v.active = p->enabled && p->instance;
        v.source = p->api && p->api->api_version >= 2 && p->api->source_size && p->api->source_read;
        v.sourceState = v.active ? p->sourceState : 0;
        v.error = p->error;
        v.status = p->status;
        v.lastLog = p->lastLog;
        v.avgMs = p->avgMs;
        if (p->api) {
            for (int i = 0; i < p->api->param_count; ++i) {
                const LcParam& d = p->api->params[i];
                PluginParamView pv;
                pv.id = d.id ? d.id : "";
                pv.label = d.label ? d.label : pv.id;
                pv.description = d.description ? d.description : "";
                pv.type = d.type;
                pv.minValue = d.min_value;
                pv.maxValue = d.max_value;
                pv.defaultValue = d.default_value;
                pv.value = p->values[i];
                pv.text = p->texts[i];
                if (d.type == LC_PARAM_LINK) {
                    const char* link = nullptr;
                    pv.text.clear();
                    if (p->enabled && p->instance && d.id) {
                        if (SafeGetText(p->api, p->instance, d.id, &link)) {
                            if (link) pv.text = link;
                        } else {
                            p->error = "Plugin ist abgestürzt und wurde deaktiviert.";
                            p->enabled = false;
                        }
                    }
                }
                pv.format = d.format ? d.format : "";
                for (int c = 0; c < d.choice_count && d.choices; ++c) pv.choices.push_back(d.choices[c] ? d.choices[c] : "");
                v.params.push_back(std::move(pv));
            }
        }
        out.push_back(std::move(v));
    }
    return out;
}

void PluginManager::SetEnabled(const std::string& id, bool enabled) {
    std::lock_guard g(lock_);
    Plugin* p = Find(id);
    if (!p) return;
    if (enabled) {
        p->error.clear();
        if (!EnsureInstance(*p)) {
            p->enabled = false;
            SettingsFor(id).enabled = false;
            return;
        }
    }
    p->enabled = enabled;
    p->avgMs = 0;
    p->status.clear();
    SettingsFor(id).enabled = enabled;
}

void PluginManager::SetParam(const std::string& id, const std::string& paramId, float value) {
    std::lock_guard g(lock_);
    Plugin* p = Find(id);
    if (!p || !p->api) return;
    for (int i = 0; i < p->api->param_count; ++i) {
        const LcParam& d = p->api->params[i];
        if (!d.id || paramId != d.id) continue;
        p->values[i] = std::clamp(value, std::min(d.min_value, d.max_value), std::max(d.min_value, d.max_value));
        SettingsFor(id).params[paramId] = p->values[i];
        if (p->instance && !SafeSetParam(p->api, p->instance, d.id, p->values[i])) {
            p->error = "Plugin ist abgestürzt und wurde deaktiviert.";
            p->enabled = false;
        }
    }
}

bool PluginManager::PollSource(Nv12Frame& out, std::string& name, const std::string& onlyId, bool read) {
    std::lock_guard g(lock_);
    bool delivered = false, result = false;
    for (auto& p : plugins_) {
        if (!p->enabled || !p->instance || !p->api || p->api->api_version < 2 || !p->api->source_size || !p->api->source_read) {
            p->sourceState = 0;
            continue;
        }
        int32_t w = 0, h = 0, active = 0;
        if (!SafeSourceSize(p->api, p->instance, &w, &h, &active)) {
            p->error = "Plugin ist abgestürzt und wurde deaktiviert.";
            p->enabled = false;
            p->sourceState = 0;
            continue;
        }
        w &= ~1;
        h &= ~1;
        const bool valid = active && w >= 16 && h >= 16 && w <= 8192 && h <= 8192;
        p->sourceState = valid ? std::clamp(active, 1, 2) : 0;
        if (!read || delivered || !valid || (!onlyId.empty() && p->id != onlyId)) continue;
        delivered = true;
        out.width = w;
        out.height = h;
        out.data.resize(static_cast<size_t>(w) * h * 3 / 2);
        LcFrame f{};
        f.width = w;
        f.height = h;
        f.y = out.data.data();
        f.y_stride = w;
        f.uv = out.data.data() + static_cast<size_t>(w) * h;
        f.uv_stride = w;
        f.timestamp_us = static_cast<int64_t>(GetTickCount64()) * 1000;
        int32_t got = 0;
        if (!SafeSourceRead(p->api, p->instance, &f, &got)) {
            p->error = "Plugin ist abgestürzt und wurde deaktiviert.";
            p->enabled = false;
            p->sourceState = 0;
            continue;
        }
        if (!got) continue;
        out.ptsUs = f.timestamp_us;
        name = p->name;
        result = true;
    }
    return result;
}

void PluginManager::SetText(const std::string& id, const std::string& paramId, const std::string& value) {
    std::lock_guard g(lock_);
    Plugin* p = Find(id);
    if (!p || !p->api) return;
    for (int i = 0; i < p->api->param_count; ++i) {
        const LcParam& d = p->api->params[i];
        if (!d.id || paramId != d.id || d.type != LC_PARAM_FILE) continue;
        p->texts[i] = value;
        SettingsFor(id).texts[paramId] = value;
        if (p->instance && !SafeSetText(p->api, p->instance, d.id, value.c_str())) {
            p->error = "Plugin ist abgestürzt und wurde deaktiviert.";
            p->enabled = false;
        }
    }
}

void PluginManager::ResetParams(const std::string& id) {
    std::lock_guard g(lock_);
    Plugin* p = Find(id);
    if (!p || !p->api) return;
    SettingsFor(id).params.clear();
    for (int i = 0; i < p->api->param_count; ++i) p->values[i] = p->api->params[i].default_value;
    ApplyParams(*p);
}

bool PluginManager::InstallFromZip(const fs::path& zip, std::string& message) {
    std::error_code ec;
    wchar_t tempBase[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempBase);
    const fs::path temp = fs::path(tempBase) / (L"lenscord-plugin-" + std::to_wstring(GetTickCount64()));
    fs::create_directories(temp, ec);

    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    const std::wstring cmd = L"\"" + (fs::path(sysDir) / L"tar.exe").wstring() + L"\" -xf \"" + zip.wstring() +
                             L"\" -C \"" + temp.wstring() + L"\"";
    if (!RunHidden(cmd)) {
        fs::remove_all(temp, ec);
        message = "Die ZIP-Datei konnte nicht entpackt werden.";
        return false;
    }

    fs::path root;
    if (fs::exists(temp / L"plugin.json", ec)) {
        root = temp;
    } else {
        for (const auto& e : fs::directory_iterator(temp, ec))
            if (e.is_directory(ec) && fs::exists(e.path() / L"plugin.json", ec)) {
                root = e.path();
                break;
            }
    }
    std::string id, name;
    if (!root.empty()) {
        std::ifstream f(root / L"plugin.json");
        auto j = nlohmann::json::parse(f, nullptr, false);
        if (!j.is_discarded() && j.is_object()) {
            id = j.value("id", std::string());
            name = j.value("name", id);
        }
    }
    if (!ValidId(id)) {
        fs::remove_all(temp, ec);
        message = "Die ZIP-Datei enthält kein gültiges Lenscord-Plugin (plugin.json fehlt oder ist fehlerhaft).";
        return false;
    }

    std::lock_guard g(lock_);
    UnloadAll();
    const fs::path target = userDir_ / FromUtf8(id);
    fs::remove_all(target, ec);
    fs::create_directories(target, ec);
    fs::copy(root, target, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    fs::remove_all(temp, ec);
    if (ec) {
        message = "Kopieren fehlgeschlagen: " + ec.message();
        Rescan();
        return false;
    }
    Rescan();
    message = "„" + name + "“ wurde installiert. Aktiviere es in der Liste.";
    return true;
}

bool PluginManager::Uninstall(const std::string& id, std::string& message) {
    std::lock_guard g(lock_);
    Plugin* p = Find(id);
    if (!p) return false;
    if (p->bundled) {
        message = "Mitgelieferte Plugins können nur deaktiviert werden.";
        return false;
    }
    const fs::path dir = p->dir;
    const std::string name = p->name;
    UnloadAll();
    std::error_code ec;
    fs::remove_all(dir, ec);
    if (ec && fs::exists(dir)) {
        std::ofstream(dir / kRemoveMarker).put('1');
        message = "„" + name + "“ wird beim nächsten Start von Lenscord entfernt.";
    } else {
        message = "„" + name + "“ wurde entfernt.";
    }
    settings_->erase(id);
    Rescan();
    return true;
}

}
