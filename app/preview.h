#pragma once
#include <d3d11.h>
#include <wrl/client.h>

#include "decoder.h"

namespace lenscord {

class Preview {
public:
    bool Init(ID3D11Device* device, ID3D11DeviceContext* context);
    void Upload(const Nv12Frame& frame);
    ID3D11ShaderResourceView* Render(int width, int height, bool mirror);
    void Clear() { hasFrame_ = false; }
    bool HasFrame() const { return hasFrame_; }
    int FrameWidth() const { return frameW_; }
    int FrameHeight() const { return frameH_; }

private:
    bool EnsurePlanes(int w, int h);
    bool EnsureTarget(int w, int h);

    template <class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11Device> device_;
    Ptr<ID3D11DeviceContext> ctx_;
    Ptr<ID3D11VertexShader> vs_;
    Ptr<ID3D11PixelShader> ps_;
    Ptr<ID3D11SamplerState> sampler_;
    Ptr<ID3D11Buffer> cbuffer_;
    Ptr<ID3D11Texture2D> texY_, texUV_;
    Ptr<ID3D11ShaderResourceView> srvY_, srvUV_;
    Ptr<ID3D11Texture2D> target_;
    Ptr<ID3D11RenderTargetView> rtv_;
    Ptr<ID3D11ShaderResourceView> targetSrv_;
    int frameW_ = 0, frameH_ = 0;
    int targetW_ = 0, targetH_ = 0;
    bool hasFrame_ = false;
};

}
