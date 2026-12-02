#pragma once
#include <windows.h>
#include <mfvirtualcamera.h>
#include <wrl/client.h>

#include <chrono>
#include <mutex>
#include <string>
#include <vector>

#include "decoder.h"

namespace lenscord {

struct VcamMode {
    int width = 0;
    int height = 0;
    int fps = 0;
    bool operator==(const VcamMode& o) const { return width == o.width && height == o.height && fps == o.fps; }
};

struct ConsumerInfo {
    bool active = false;
    int width = 0, height = 0, fps = 0;
};

class VcamHost {
public:
    ~VcamHost() { Unregister(); CloseShared(); }

    static bool IsInstalled();
    static bool IsCurrent();
    static bool ManagedBySetup();  // running from the installed location
    static bool IsSupported();
    static int InstallFromCommandLine(bool install);
    static bool LaunchElevatedInstaller(bool install);

    void SetFormats(const std::vector<VcamMode>& modes);
    void Update();

    bool Registered() const { return camera_ != nullptr; }
    const std::string& Error() const { return error_; }
    const std::vector<VcamMode>& Formats() const { return formats_; }

    void WriteFrame(const Nv12Frame& frame);
    void SetMirror(bool mirror) { mirror_ = mirror; }
    ConsumerInfo Consumer();

private:
    bool Register();
    void Unregister();
    bool OpenShared();
    void CloseShared();

    Microsoft::WRL::ComPtr<IMFVirtualCamera> camera_;
    std::vector<VcamMode> formats_;
    std::vector<VcamMode> registeredFormats_;
    bool dirty_ = true;
    std::string error_;
    std::chrono::steady_clock::time_point nextRegisterAttempt_{};

    std::mutex shmLock_;
    HANDLE mapping_ = nullptr;
    HANDLE event_ = nullptr;
    void* view_ = nullptr;
    std::chrono::steady_clock::time_point nextOpenAttempt_{};
    bool mirror_ = false;
};

}
