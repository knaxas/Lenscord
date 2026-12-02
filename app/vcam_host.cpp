#include "vcam_host.h"

#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "shared_frame.h"

namespace fs = std::filesystem;

namespace lenscord {
namespace {

fs::path ExeDir() {
    wchar_t p[MAX_PATH]{};
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return fs::path(p).parent_path();
}

fs::path InstallDir() {
    PWSTR pf = nullptr;
    fs::path dir = L"C:\\Program Files";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &pf))) dir = pf;
    CoTaskMemFree(pf);
    return dir / L"Lenscord";
}

std::wstring ClsidKey() { return std::wstring(L"SOFTWARE\\Classes\\CLSID\\") + shm::kSourceClsidString + L"\\InprocServer32"; }

using RegFn = HRESULT(STDAPICALLTYPE*)();

HRESULT CallRegistration(const fs::path& dll, const char* fn) {
    HMODULE m = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) return HRESULT_FROM_WIN32(GetLastError());
    auto f = reinterpret_cast<RegFn>(GetProcAddress(m, fn));
    HRESULT hr = f ? f() : E_NOINTERFACE;
    FreeLibrary(m);
    return hr;
}

}

bool VcamHost::IsSupported() {
    BOOL supported = FALSE;
    return SUCCEEDED(MFIsVirtualCameraTypeSupported(MFVirtualCameraType_SoftwareCameraSource, &supported)) && supported;
}

static fs::path RegisteredPath() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, ClsidKey().c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return {};
    wchar_t path[MAX_PATH]{};
    DWORD size = sizeof(path);
    DWORD type = 0;
    LSTATUS st = RegQueryValueExW(key, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(path), &size);
    RegCloseKey(key);
    return st == ERROR_SUCCESS ? fs::path(path) : fs::path();
}

bool VcamHost::IsInstalled() {
    const fs::path p = RegisteredPath();
    std::error_code ec;
    return !p.empty() && fs::exists(p, ec);
}

bool VcamHost::IsCurrent() {
    const fs::path registered = RegisteredPath();
    const fs::path expected = InstallDir() / L"LenscordVCam.dll";
    if (registered.empty() || _wcsicmp(registered.c_str(), expected.c_str()) != 0) return false;
    std::error_code ec;
    const fs::path shipped = ExeDir() / L"LenscordVCam.dll";
    if (!fs::exists(shipped, ec)) return fs::exists(expected, ec);
    return fs::file_size(shipped, ec) == fs::file_size(expected, ec) &&
           fs::last_write_time(shipped, ec) == fs::last_write_time(expected, ec);
}

bool VcamHost::ManagedBySetup() {
    std::error_code ec;
    return fs::equivalent(ExeDir(), InstallDir(), ec);
}

int VcamHost::InstallFromCommandLine(bool install) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const fs::path dir = InstallDir();
    const fs::path target = dir / L"LenscordVCam.dll";
    std::error_code ec;
    int result = 0;

    if (install) {
        const fs::path source = ExeDir() / L"LenscordVCam.dll";
        if (!fs::exists(source, ec)) return 2;
        fs::create_directories(dir, ec);
        if (!fs::equivalent(source, target, ec)) {
            if (fs::exists(target, ec)) {
                fs::path old = target;
                old += L".old-" + std::to_wstring(GetTickCount64());
                if (MoveFileExW(target.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING))
                    MoveFileExW(old.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
            }
            if (!CopyFileW(source.c_str(), target.c_str(), FALSE)) return 3;
        }
        const fs::path legacy = dir.parent_path() / L"CamoCopy";
        for (const wchar_t* name : {L"CamoCopyVCam.dll"}) {
            const fs::path file = legacy / name;
            if (fs::exists(file, ec) && !DeleteFileW(file.c_str()))
                MoveFileExW(file.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
        }
        fs::remove(legacy, ec);
        if (FAILED(CallRegistration(target, "DllRegisterServer"))) result = 4;
        fs::create_directories(shm::kFormatsDir, ec);
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;BU)(A;OICI;FR;;;LS)", SDDL_REVISION_1, &sd,
                nullptr)) {
            SetFileSecurityW(shm::kFormatsDir, DACL_SECURITY_INFORMATION, sd);
            LocalFree(sd);
        }
    } else {
        CallRegistration(target, "DllUnregisterServer");
        if (!DeleteFileW(target.c_str())) MoveFileExW(target.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
    CoUninitialize();
    return result;
}

bool VcamHost::LaunchElevatedInstaller(bool install) {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = exe;
    sei.lpParameters = install ? L"--install" : L"--uninstall";
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) return false;
    WaitForSingleObject(sei.hProcess, 30000);
    DWORD code = 1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    return code == 0;
}

void VcamHost::SetFormats(const std::vector<VcamMode>& modes) {
    if (modes == formats_) return;
    formats_ = modes;
    dirty_ = true;
}

void VcamHost::Update() {
    if (!IsInstalled() || !IsCurrent()) {
        if (camera_) Unregister();
        error_ = IsInstalled() ? "Treiber veraltet" : "Treiber nicht installiert";
        return;
    }
    if (formats_.empty()) return;
    if (camera_ && !dirty_) return;
    if (camera_ && dirty_ && Consumer().active) return;
    if (std::chrono::steady_clock::now() < nextRegisterAttempt_) return;

    std::error_code ec;
    fs::create_directories(shm::kFormatsDir, ec);
    {
        std::ofstream f(shm::kFormatsFile, std::ios::trunc);
        for (const auto& m : formats_) f << m.width << ' ' << m.height << ' ' << m.fps << '\n';
    }
    if (camera_ && registeredFormats_ == formats_) {
        dirty_ = false;
        return;
    }
    Unregister();
    if (Register()) {
        registeredFormats_ = formats_;
        dirty_ = false;
        error_.clear();
    } else {
        nextRegisterAttempt_ = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }
}

bool VcamHost::Register() {
    if (!IsSupported()) {
        error_ = "Virtuelle Kameras werden erst ab Windows 11 unterstÃ¼tzt";
        return false;
    }
    Microsoft::WRL::ComPtr<IMFVirtualCamera> cam;
    HRESULT hr = MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource, MFVirtualCameraLifetime_Session,
                                       MFVirtualCameraAccess_CurrentUser, shm::kCameraFriendlyName,
                                       shm::kSourceClsidString, nullptr, 0, &cam);
    if (SUCCEEDED(hr)) hr = cam->Start(nullptr);
    if (FAILED(hr)) {
        std::ostringstream s;
        s << "Registrierung fehlgeschlagen (0x" << std::hex << static_cast<unsigned long>(hr) << ")";
        error_ = s.str();
        if (cam) cam->Shutdown();
        return false;
    }
    camera_ = cam;
    return true;
}

void VcamHost::Unregister() {
    if (!camera_) return;
    camera_->Remove();
    camera_->Shutdown();
    camera_.Reset();
}

bool VcamHost::OpenShared() {
    if (view_) return true;
    auto now = std::chrono::steady_clock::now();
    if (now < nextOpenAttempt_) return false;
    nextOpenAttempt_ = now + std::chrono::milliseconds(500);

    HANDLE m = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, shm::kMappingName);
    if (!m) return false;
    void* v = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!v) {
        CloseHandle(m);
        return false;
    }
    auto* hdr = static_cast<shm::Header*>(v);
    if (hdr->magic != shm::kMagic || hdr->version != shm::kVersion) {
        UnmapViewOfFile(v);
        CloseHandle(m);
        return false;
    }
    mapping_ = m;
    view_ = v;
    event_ = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, shm::kFrameEventName);
    return true;
}

void VcamHost::CloseShared() {
    if (view_) UnmapViewOfFile(view_);
    if (event_) CloseHandle(event_);
    if (mapping_) CloseHandle(mapping_);
    view_ = nullptr;
    event_ = nullptr;
    mapping_ = nullptr;
}

void VcamHost::WriteFrame(const Nv12Frame& frame) {
    std::lock_guard g(shmLock_);
    if (!OpenShared()) return;
    if (frame.width <= 0 || frame.height <= 0 || static_cast<uint32_t>(frame.width) > shm::kMaxWidth ||
        static_cast<uint32_t>(frame.height) > shm::kMaxHeight)
        return;
    auto* hdr = static_cast<shm::Header*>(view_);
    const LONG64 latest = hdr->latestSlot;
    const uint32_t slot = latest < 0 ? 0 : static_cast<uint32_t>((latest + 1) % shm::kSlotCount);
    shm::Slot& s = hdr->slots[slot];

    InterlockedIncrement64(&s.seq);
    std::memcpy(shm::SlotData(view_, slot), frame.data.data(),
                static_cast<size_t>(frame.width) * frame.height * 3 / 2);
    s.width = frame.width;
    s.height = frame.height;
    s.frameNumber = InterlockedIncrement64(&hdr->frameNumber);
    InterlockedIncrement64(&s.seq);
    InterlockedExchange64(&hdr->latestSlot, slot);
    InterlockedExchange(&hdr->mirror, mirror_ ? 1 : 0);
    InterlockedExchange64(&hdr->writerHeartbeat, static_cast<LONG64>(GetTickCount64()));
    if (event_) SetEvent(event_);
}

ConsumerInfo VcamHost::Consumer() {
    ConsumerInfo c;
    std::lock_guard g(shmLock_);
    if (!OpenShared()) return c;
    auto* hdr = static_cast<shm::Header*>(view_);
    InterlockedExchange(&hdr->mirror, mirror_ ? 1 : 0);
    const ULONGLONG age = GetTickCount64() - static_cast<ULONGLONG>(hdr->consumerHeartbeat);
    c.active = hdr->consumerWidth > 0 && age < 1500;
    c.width = hdr->consumerWidth;
    c.height = hdr->consumerHeight;
    c.fps = hdr->consumerFps;
    return c;
}

}
