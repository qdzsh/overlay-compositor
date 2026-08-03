#include "renderer.h"

#include <d3dcompiler.h>
#include <dxgi.h>
#include <dxgi1_2.h>

#include <cstdio>
#include <cstring>

using namespace Microsoft::WRL;

Renderer::Renderer(FrameStore& store) : store_(store) {}

bool Renderer::init(HWND hwnd, UINT outputIndex) {
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2,
                                   D3D11_SDK_VERSION, &device_, nullptr, &ctx_);
    if (FAILED(hr)) return false;

    ComPtr<IDXGIDevice> dxgiDev;
    if (FAILED(device_->QueryInterface(IID_PPV_ARGS(&dxgiDev)))) return false;

    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDev->GetAdapter(&adapter))) return false;

    ComPtr<IDXGIOutput> target;
    for (UINT i = 0; ; ++i) {
        ComPtr<IDXGIOutput> out;
        if (adapter->EnumOutputs(i, &out) == DXGI_ERROR_NOT_FOUND) break;
        if (i == outputIndex) target = out;
    }
    if (!target) return false;

    DXGI_OUTPUT_DESC od;
    if (FAILED(target->GetDesc(&od))) return false;
    width_ = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
    height_ = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;

    SetWindowPos(hwnd, HWND_TOPMOST, od.DesktopCoordinates.left,
                 od.DesktopCoordinates.top, width_, height_,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);

    if (FAILED(DCompositionCreateDevice(dxgiDev.Get(), IID_PPV_ARGS(&comp_))))
        return false;
    if (FAILED(comp_->CreateTarget(hwnd, TRUE, &target_))) return false;
    if (FAILED(comp_->CreateVisual(&visual_))) return false;
    if (FAILED(target_->SetRoot(visual_.Get()))) return false;
    if (FAILED(comp_->CreateSurface(width_, height_, DXGI_FORMAT_B8G8R8A8_UNORM,
                                    DXGI_ALPHA_MODE_PREMULTIPLIED, &surface_)))
        return false;
    if (FAILED(visual_->SetContent(surface_.Get()))) return false;

    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
    ComPtr<ID3DBlob> vsBlob, psBlob, err;
    hr = D3DCompileFromFile(L"shaders.hlsl", nullptr, nullptr, "VSMain", "vs_5_0",
                            flags, 0, &vsBlob, &err);
    if (FAILED(hr)) {
        if (err) fprintf(stderr, "VS compile: %.*s\n", (int)err->GetBufferSize(),
                         (const char*)err->GetBufferPointer());
        return false;
    }
    hr = D3DCompileFromFile(L"shaders.hlsl", nullptr, nullptr, "PSMain", "ps_5_0",
                            flags, 0, &psBlob, &err);
    if (FAILED(hr)) {
        if (err) fprintf(stderr, "PS compile: %.*s\n", (int)err->GetBufferSize(),
                         (const char*)err->GetBufferPointer());
        return false;
    }
    if (FAILED(device_->CreateVertexShader(vsBlob->GetBufferPointer(),
                                           vsBlob->GetBufferSize(), nullptr, &vs_)))
        return false;
    if (FAILED(device_->CreatePixelShader(psBlob->GetBufferPointer(),
                                          psBlob->GetBufferSize(), nullptr, &ps_)))
        return false;

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(ChromaCB);
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_))) return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width_;
    td.Height = height_;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DYNAMIC;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &srcTex_))) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC svd{};
    svd.Format = td.Format;
    svd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    svd.Texture2D.MipLevels = 1;
    if (FAILED(device_->CreateShaderResourceView(srcTex_.Get(), &svd, &srv_)))
        return false;

    QueryPerformanceFrequency(&qpcFreq_);
    QueryPerformanceCounter(&statsStart_);
    return true;
}

void Renderer::run() {
    MSG msg;
    for (;;) {
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT) return;
        }
        present();
    }
}

void Renderer::present() {
    {
        std::lock_guard<std::mutex> lk(store_.mtx);
        int idx = store_.writeIdx;
        if (!store_.bgra[idx].empty()) {
            D3D11_MAPPED_SUBRESOURCE m;
            if (SUCCEEDED(ctx_->Map(srcTex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                const uint8_t* src = store_.bgra[idx].data();
                const UINT32 w = store_.width, h = store_.height;
                for (UINT32 yy = 0; yy < h; ++yy)
                    memcpy((uint8_t*)m.pData + (size_t)yy * m.RowPitch,
                           src + (size_t)yy * w * 4, (size_t)w * 4);
                ctx_->Unmap(srcTex_.Get(), 0);
                lastTick_ = store_.captureTick;
            }
        }
    }

    POINT offset{};
    IUnknown* obj = nullptr;
    HRESULT hr = surface_->BeginDraw(nullptr, &offset, &obj);
    if (FAILED(hr)) {
        Sleep(1);
        return;
    }
    if (obj) {
        ComPtr<ID3D11Texture2D> tex;
        if (SUCCEEDED(obj->QueryInterface(IID_PPV_ARGS(&tex)))) {
            D3D11_RENDER_TARGET_VIEW_DESC rvd{};
            rvd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            rvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            ComPtr<ID3D11RenderTargetView> rtv;
            if (SUCCEEDED(device_->CreateRenderTargetView(tex.Get(), &rvd, &rtv))) {
                ctx_->UpdateSubresource(cb_.Get(), 0, nullptr, &chroma_, 0, 0);
                ID3D11RenderTargetView* r = rtv.Get();
                ctx_->OMSetRenderTargets(1, &r, nullptr);
                const float clear[4] = {0, 0, 0, 0};
                ctx_->ClearRenderTargetView(r, clear);
                ctx_->VSSetShader(vs_.Get(), nullptr, 0);
                ctx_->PSSetShader(ps_.Get(), nullptr, 0);
                ctx_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
                ID3D11ShaderResourceView* srv = srv_.Get();
                ctx_->PSSetShaderResources(0, 1, &srv);
                ctx_->Draw(3, 0);
                ID3D11RenderTargetView* nullrtv = nullptr;
                ctx_->OMSetRenderTargets(1, &nullrtv, nullptr);
                ctx_->Flush();
            }
        }
        obj->Release();
    }
    surface_->EndDraw();
    comp_->Commit();
    comp_->WaitForCommitCompletion();

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (lastTick_ != 0) {
        double age = (double)(now.QuadPart - lastTick_) * 1000.0 / qpcFreq_.QuadPart;
        if (age >= 0) {
            if (frameCount_ == 0)
                minAge_ = maxAge_ = age;
            if (age < minAge_) minAge_ = age;
            if (age > maxAge_) maxAge_ = age;
            ageSum_ += age;
            frameCount_++;
        }
    }

    double elapsed = (double)(now.QuadPart - statsStart_.QuadPart) * 1000.0 /
                     qpcFreq_.QuadPart;
    if (elapsed >= 2000.0 && frameCount_ > 0) {
        printf("present %5.1f fps | pipeline latency avg %6.2f min %6.2f max %6.2f ms\n",
               frameCount_ * 1000.0 / elapsed, ageSum_ / frameCount_, minAge_, maxAge_);
        ageSum_ = 0;
        frameCount_ = 0;
        minAge_ = maxAge_ = 0;
        statsStart_ = now;
    }
}
