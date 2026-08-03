#pragma once

#include "capture.h"

#include <d3d11.h>
#include <dcomp.h>
#include <wrl/client.h>

struct ChromaCB {
    float blackThreshold = 0.01f;
    float blackSoftness = 0.01f;
    float pad0 = 0.0f;
    float pad1 = 0.0f;
    float alpha = 1.0f;
    float pad2 = 0.0f;
    float pad3 = 0.0f;
    float pad4 = 0.0f;
    float pad5 = 0.0f;
};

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
    Microsoft::WRL::ComPtr<ID3D11Texture2D> srcTex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_;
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
