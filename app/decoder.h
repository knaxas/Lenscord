#pragma once
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lenscord {

struct Nv12Frame {
    int width = 0;
    int height = 0;
    int64_t ptsUs = 0;
    std::vector<uint8_t> data;
};

class Decoder {
public:
    using FrameCallback = std::function<void(Nv12Frame&)>;

    ~Decoder() { Shutdown(); }
    static bool IsCodecAvailable(const std::string& codec);

    bool Init(const std::string& codec, int width, int height, int fps, bool allowHardware);
    void Shutdown();
    bool Decode(const uint8_t* data, size_t size, int64_t ptsUs, bool keyframe, const FrameCallback& cb);

    bool IsHardware() const { return hardware_; }
    const std::string& Name() const { return name_; }
    const std::string& LastError() const { return error_; }

private:
    bool SetupD3D();
    bool NegotiateOutput();
    bool Drain(const FrameCallback& cb);
    bool ExtractFrame(IMFSample* sample, Nv12Frame& out);

    Microsoft::WRL::ComPtr<IMFTransform> mft_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IMFDXGIDeviceManager> manager_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
    MFT_OUTPUT_STREAM_INFO streamInfo_{};
    bool hardware_ = false;
    int codedWidth_ = 0, codedHeight_ = 0;
    int displayWidth_ = 0, displayHeight_ = 0;
    std::string name_;
    std::string error_;
    Nv12Frame frame_;
};

}
