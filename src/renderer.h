#pragma once

#include "capture.h"

#include <d3d11.h>
#include <dcomp.h>
#include <wrl/client.h>

// Must mirror the shader's cbuffer exactly (float4 blackKey; float4 extra;) and
// stay a multiple of 16 bytes, or CreateBuffer rejects it with E_INVALIDARG.
struct ChromaCB {
    float blackThreshold = 0.01f;
    float blackSoftness = 0.01f;
    float pad0 = 0.0f;
    float pad1 = 0.0f;
    float alpha = 1.0f;
    float pad2 = 0.0f;
    float pad3 = 0.0f;
    float pad4 = 0.0f;
};
static_assert(sizeof(ChromaCB) % 16 == 0, "constant buffer must be 16-byte aligned");

class Renderer {
public:
    explicit Renderer(FrameStore& store);

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool init(HWND hwnd, UINT outputIndex);
    void run();
    void setChroma(const ChromaCB& cb) { chroma_ = cb; }

private:
    void present();

    FrameStore& store_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> comp_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> target_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> visual_;
    Microsoft::WRL::ComPtr<IDCompositionSurface> surface_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
    // BGRA path (YUY2 sources)
    Microsoft::WRL::ComPtr<ID3D11Texture2D> srcTex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_;
    // NV12 path: planes uploaded separately, converted in the pixel shader
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texY_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texUV_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srvY_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srvUV_;
    ChromaCB chroma_;
    UINT width_ = 0;
    UINT height_ = 0;
    int64_t lastTick_ = 0;
    LARGE_INTEGER qpcFreq_{};
    LARGE_INTEGER statsStart_{};
    long frameCount_ = 0;
    double ageSum_ = 0;
    double minAge_ = 0;
    double maxAge_ = 0;
};
