#include "preview.h"

#include <d3dcompiler.h>

#include <cstring>

namespace lenscord {
namespace {

const char kShader[] = R"(
Texture2D<float>  texY  : register(t0);
Texture2D<float2> texUV : register(t1);
SamplerState samp : register(s0);
cbuffer Params : register(b0) { float mirror; float3 pad; };

struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    o.uv = uv;
    return o;
}

float4 PSMain(VSOut i) : SV_Target {
    float2 uv = i.uv;
    if (mirror > 0.5) uv.x = 1.0 - uv.x;
    float  y = (texY.Sample(samp, uv) - 16.0 / 255.0) * (255.0 / 219.0);
    float2 c = (texUV.Sample(samp, uv) - 128.0 / 255.0) * (255.0 / 224.0);
    float3 rgb = float3(y + 1.5748 * c.y, y - 0.1873 * c.x - 0.4681 * c.y, y + 1.8556 * c.x);
    return float4(saturate(rgb), 1.0);
}
)";

}

bool Preview::Init(ID3D11Device* device, ID3D11DeviceContext* context) {
    device_ = device;
    ctx_ = context;
    Ptr<ID3DBlob> vsb, psb, err;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "preview", nullptr, nullptr, "VSMain", "vs_4_0", 0, 0, &vsb, &err)))
        return false;
    if (FAILED(D3DCompile(kShader, sizeof(kShader) - 1, "preview", nullptr, nullptr, "PSMain", "ps_4_0", 0, 0, &psb, &err)))
        return false;
    if (FAILED(device_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_))) return false;
    if (FAILED(device_->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_))) return false;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&sd, &sampler_))) return false;

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 16;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return SUCCEEDED(device_->CreateBuffer(&bd, nullptr, &cbuffer_));
}

bool Preview::EnsurePlanes(int w, int h) {
    if (texY_ && w == frameW_ && h == frameH_) return true;
    texY_.Reset();
    texUV_.Reset();
    srvY_.Reset();
    srvUV_.Reset();

    auto make = [&](int tw, int th, DXGI_FORMAT fmt, Ptr<ID3D11Texture2D>& tex, Ptr<ID3D11ShaderResourceView>& srv) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = tw;
        d.Height = th;
        d.MipLevels = 0;
        d.ArraySize = 1;
        d.Format = fmt;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        return SUCCEEDED(device_->CreateTexture2D(&d, nullptr, &tex)) &&
               SUCCEEDED(device_->CreateShaderResourceView(tex.Get(), nullptr, &srv));
    };
    if (!make(w, h, DXGI_FORMAT_R8_UNORM, texY_, srvY_) || !make(w / 2, h / 2, DXGI_FORMAT_R8G8_UNORM, texUV_, srvUV_)) {
        texY_.Reset();
        return false;
    }
    frameW_ = w;
    frameH_ = h;
    return true;
}

void Preview::Upload(const Nv12Frame& f) {
    if (f.width <= 0 || f.height <= 0 || f.data.size() < static_cast<size_t>(f.width) * f.height * 3 / 2) return;
    if (!EnsurePlanes(f.width, f.height)) return;
    ctx_->UpdateSubresource(texY_.Get(), 0, nullptr, f.data.data(), f.width, 0);
    ctx_->UpdateSubresource(texUV_.Get(), 0, nullptr, f.data.data() + static_cast<size_t>(f.width) * f.height, f.width, 0);
    ctx_->GenerateMips(srvY_.Get());
    ctx_->GenerateMips(srvUV_.Get());
    hasFrame_ = true;
}

bool Preview::EnsureTarget(int w, int h) {
    if (target_ && w == targetW_ && h == targetH_) return true;
    target_.Reset();
    rtv_.Reset();
    targetSrv_.Reset();
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if (FAILED(device_->CreateTexture2D(&d, nullptr, &target_)) ||
        FAILED(device_->CreateRenderTargetView(target_.Get(), nullptr, &rtv_)) ||
        FAILED(device_->CreateShaderResourceView(target_.Get(), nullptr, &targetSrv_))) {
        target_.Reset();
        return false;
    }
    targetW_ = w;
    targetH_ = h;
    return true;
}

ID3D11ShaderResourceView* Preview::Render(int width, int height, bool mirror) {
    if (!hasFrame_ || width < 2 || height < 2 || !EnsureTarget(width, height)) return nullptr;

    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx_->Map(cbuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float params[4] = {mirror ? 1.0f : 0.0f, 0, 0, 0};
        std::memcpy(m.pData, params, sizeof(params));
        ctx_->Unmap(cbuffer_.Get(), 0);
    }

    ID3D11RenderTargetView* rtv = rtv_.Get();
    ctx_->OMSetRenderTargets(1, &rtv, nullptr);
    ctx_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ctx_->OMSetDepthStencilState(nullptr, 0);
    ctx_->RSSetState(nullptr);
    D3D11_VIEWPORT vp{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    ctx_->RSSetViewports(1, &vp);
    ctx_->IASetInputLayout(nullptr);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx_->VSSetShader(vs_.Get(), nullptr, 0);
    ctx_->PSSetShader(ps_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* srvs[2] = {srvY_.Get(), srvUV_.Get()};
    ctx_->PSSetShaderResources(0, 2, srvs);
    ID3D11SamplerState* s = sampler_.Get();
    ctx_->PSSetSamplers(0, 1, &s);
    ID3D11Buffer* cb = cbuffer_.Get();
    ctx_->PSSetConstantBuffers(0, 1, &cb);
    ctx_->Draw(3, 0);

    ID3D11ShaderResourceView* nullSrv[2] = {};
    ctx_->PSSetShaderResources(0, 2, nullSrv);
    ID3D11RenderTargetView* nullRtv = nullptr;
    ctx_->OMSetRenderTargets(1, &nullRtv, nullptr);
    return targetSrv_.Get();
}

}
