#pragma once
#include <windows.h>
#include <cstdint>

namespace lenscord::shm {

inline constexpr wchar_t kMappingName[] = L"Global\\LenscordVirtualCameraFrames";
inline constexpr wchar_t kFrameEventName[] = L"Global\\LenscordVirtualCameraNewFrame";
inline constexpr wchar_t kObjectSddl[] = L"D:(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;BA)(A;;GA;;;IU)";

inline constexpr uint32_t kMagic = 0x46434D43;
inline constexpr uint32_t kVersion = 1;
inline constexpr uint32_t kMaxWidth = 7680;
inline constexpr uint32_t kMaxHeight = 4320;
inline constexpr uint32_t kSlotCount = 3;
inline constexpr uint64_t kSlotBytes = uint64_t(kMaxWidth) * kMaxHeight * 3 / 2;
inline constexpr uint64_t kHeaderBytes = 4096;
inline constexpr uint64_t kTotalBytes = kHeaderBytes + kSlotBytes * kSlotCount;

struct alignas(64) Slot {
    volatile LONG64 seq;
    volatile LONG width;
    volatile LONG height;
    volatile LONG64 frameNumber;
};

struct Header {
    uint32_t magic;
    uint32_t version;
    volatile LONG64 latestSlot;
    volatile LONG64 frameNumber;
    volatile LONG64 writerHeartbeat;
    volatile LONG mirror;
    volatile LONG consumerWidth;
    volatile LONG consumerHeight;
    volatile LONG consumerFps;
    volatile LONG64 consumerHeartbeat;
    Slot slots[kSlotCount];
};
static_assert(sizeof(Header) <= kHeaderBytes, "header too large");

inline uint8_t* SlotData(void* base, uint32_t slot) {
    return static_cast<uint8_t*>(base) + kHeaderBytes + kSlotBytes * slot;
}

inline constexpr wchar_t kFormatsDir[] = L"C:\\ProgramData\\Lenscord";
inline constexpr wchar_t kFormatsFile[] = L"C:\\ProgramData\\Lenscord\\vcam_formats.txt";

inline constexpr GUID kSourceClsid = {0x47e0c8dd, 0x7c9a, 0x4889, {0x89, 0xd8, 0xa7, 0x3b, 0xbc, 0x20, 0xa9, 0x0d}};
inline constexpr wchar_t kSourceClsidString[] = L"{47E0C8DD-7C9A-4889-89D8-A73BBC20A90D}";
inline constexpr wchar_t kCameraFriendlyName[] = L"Lenscord Kamera";

}
