#include "renderer.h"

#include <d3dcompiler.h>
#include <dxgi.h>
#include <dxgi1_2.h>

#include <cstdio>
#include <cstring>

using namespace Microsoft::WRL;

// Every init step reports its own HRESULT: a silent failure here is impossible to
// diagnose from the outside.
#define CHECK_HR(call)                                       \
    do {                                                     \
        HRESULT _hr = (call);                                \
        if (FAILED(_hr)) {                                   \
            printf("%s failed: 0x%08lX\n", #call, _hr);      \
            return false;                                    \
        }                                                    \
    } while (0)

Renderer::Renderer(FrameStore& store) : store_(store) {}

bool Renderer::init(HWND hwnd, UINT outputIndex) {
    // On a hybrid/multi-GPU machine the default adapter is often the one with no
    // display attached, so walk every adapter's outputs and build a flat monitor
    // list; outputIndex selects from that, and the device is created on whichever
    // adapter actually drives the chosen monitor.
    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        printf("CreateDXGIFactory1 failed: 0x%08lX\n", hr);
        return false;
    }

    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> target;
    UINT monitorCount = 0;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> ad;
        if (factory->EnumAdapters1(a, &ad) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 ades{};
        ad->GetDesc1(&ades);
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> out;
            if (ad->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC odesc{};
            out->GetDesc(&odesc);
            printf("monitor %u: %ls on %ls (%dx%d)\n", monitorCount, odesc.DeviceName,
                   ades.Description,
                   odesc.DesktopCoordinates.right - odesc.DesktopCoordinates.left,
                   odesc.DesktopCoordinates.bottom - odesc.DesktopCoordinates.top);
            if (monitorCount == outputIndex) {
                target = out;
                adapter = ad;
            }
            ++monitorCount;
        }
    }
    if (!target) {
        printf("monitor index %u out of range (%u monitor(s) found)\n", outputIndex,
               monitorCount);
        return false;
    }

    // Passing an explicit adapter requires D3D_DRIVER_TYPE_UNKNOWN.
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                           D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2,
                           D3D11_SDK_VERSION, &device_, nullptr, &ctx_);
    if (FAILED(hr)) {
        printf("D3D11CreateDevice failed: 0x%08lX\n", hr);
        return false;
    }

    ComPtr<IDXGIDevice> dxgiDev;
    hr = device_->QueryInterface(IID_PPV_ARGS(&dxgiDev));
    if (FAILED(hr)) {
        printf("QueryInterface(IDXGIDevice) failed: 0x%08lX\n", hr);
        return false;
    }

    DXGI_OUTPUT_DESC od;
    hr = target->GetDesc(&od);
    if (FAILED(hr)) {
        printf("IDXGIOutput::GetDesc failed: 0x%08lX\n", hr);
        return false;
    }
    printf("target monitor: %ux%u at (%d,%d)\n",
           od.DesktopCoordinates.right - od.DesktopCoordinates.left,
           od.DesktopCoordinates.bottom - od.DesktopCoordinates.top,
           od.DesktopCoordinates.left, od.DesktopCoordinates.top);
    width_ = od.DesktopCoordinates.right - od.DesktopCoordinates.left;
    height_ = od.DesktopCoordinates.bottom - od.DesktopCoordinates.top;

    SetWindowPos(hwnd, HWND_TOPMOST, od.DesktopCoordinates.left,
                 od.DesktopCoordinates.top, width_, height_,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);

    hr = DCompositionCreateDevice(dxgiDev.Get(), IID_PPV_ARGS(&comp_));
    if (FAILED(hr)) {
        printf("DCompositionCreateDevice failed: 0x%08lX\n", hr);
        return false;
    }
    hr = comp_->CreateTargetForHwnd(hwnd, TRUE, &target_);
    if (FAILED(hr)) {
        printf("CreateTargetForHwnd failed: 0x%08lX\n", hr);
        return false;
    }
    CHECK_HR(comp_->CreateVisual(&visual_));
    CHECK_HR(target_->SetRoot(visual_.Get()));
    hr = comp_->CreateSurface(width_, height_, DXGI_FORMAT_B8G8R8A8_UNORM,
                              DXGI_ALPHA_MODE_PREMULTIPLIED, &surface_);
    if (FAILED(hr)) {
        printf("CreateSurface %ux%u failed: 0x%08lX\n", width_, height_, hr);
        return false;
    }
    CHECK_HR(visual_->SetContent(surface_.Get()));

    // Shader source lives in the binary's resources, so there is no companion file
    // to lose and the working directory is irrelevant.
    // MAKEINTRESOURCEW(10) is RT_RCDATA; the RT_* macros follow the ANSI/Unicode
    // build setting and this project builds without UNICODE defined.
    HRSRC res = FindResourceW(nullptr, L"SHADERS", MAKEINTRESOURCEW(10));
    HGLOBAL resData = res ? LoadResource(nullptr, res) : nullptr;
    const void* shaderSrc = resData ? LockResource(resData) : nullptr;
    const DWORD shaderLen = res ? SizeofResource(nullptr, res) : 0;
    if (!shaderSrc || shaderLen == 0) {
        printf("embedded shader resource missing\n");
        return false;
    }

    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
    ComPtr<ID3DBlob> vsBlob, psBlob, err;
    hr = D3DCompile(shaderSrc, shaderLen, "shaders.hlsl", nullptr, nullptr, "VSMain",
                    "vs_5_0", flags, 0, &vsBlob, &err);
    if (FAILED(hr)) {
        printf("VS compile failed: 0x%08lX %.*s\n", hr,
               err ? (int)err->GetBufferSize() : 0,
               err ? (const char*)err->GetBufferPointer() : "");
        return false;
    }
    const char* psEntry = store_.nv12 ? "PSMainNV12" : "PSMain";
    hr = D3DCompile(shaderSrc, shaderLen, "shaders.hlsl", nullptr, nullptr, psEntry,
                    "ps_5_0", flags, 0, &psBlob, &err);
    if (FAILED(hr)) {
        printf("PS compile failed: 0x%08lX %.*s\n", hr,
               err ? (int)err->GetBufferSize() : 0,
               err ? (const char*)err->GetBufferPointer() : "");
        return false;
    }
    CHECK_HR(device_->CreateVertexShader(vsBlob->GetBufferPointer(),
                                         vsBlob->GetBufferSize(), nullptr, &vs_));
    CHECK_HR(device_->CreatePixelShader(psBlob->GetBufferPointer(),
                                        psBlob->GetBufferSize(), nullptr, &ps_));

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(ChromaCB);
    cbd.Usage = D3D11_USAGE_DEFAULT;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    CHECK_HR(device_->CreateBuffer(&cbd, nullptr, &cb_));

    // The source texture must match the capture frame, not the monitor: present()
    // copies store_.width x store_.height rows into it, and the shader stretches
    // the result across the monitor-sized viewport.
    if (store_.width == 0 || store_.height == 0) return false;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = store_.width;
    td.Height = store_.height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DYNAMIC;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    D3D11_SHADER_RESOURCE_VIEW_DESC svd{};
    svd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    svd.Texture2D.MipLevels = 1;

    if (store_.nv12) {
        // Two single-plane textures rather than a DXGI_FORMAT_NV12 texture, which
        // needs per-GPU format support; R8 / R8G8 are universally available.
        td.Format = DXGI_FORMAT_R8_UNORM;
        CHECK_HR(device_->CreateTexture2D(&td, nullptr, &texY_));
        svd.Format = DXGI_FORMAT_R8_UNORM;
        CHECK_HR(device_->CreateShaderResourceView(texY_.Get(), &svd, &srvY_));

        td.Width = store_.width / 2;
        td.Height = store_.height / 2;
        td.Format = DXGI_FORMAT_R8G8_UNORM;
        CHECK_HR(device_->CreateTexture2D(&td, nullptr, &texUV_));
        svd.Format = DXGI_FORMAT_R8G8_UNORM;
        CHECK_HR(device_->CreateShaderResourceView(texUV_.Get(), &svd, &srvUV_));
    } else {
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        CHECK_HR(device_->CreateTexture2D(&td, nullptr, &srcTex_));
        svd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        CHECK_HR(device_->CreateShaderResourceView(srcTex_.Get(), &svd, &srv_));
    }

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
        // Presents outrun the capture rate, so most passes would re-upload pixels
        // the GPU already has. Upload only when the capture thread published a new
        // frame; this also shortens the window the capture thread waits on the lock.
        if (store_.captureTick != lastTick_ && !store_.frame[idx].empty()) {
            const uint8_t* src = store_.frame[idx].data();
            const UINT32 w = store_.width, h = store_.height;
            D3D11_MAPPED_SUBRESOURCE m;
            if (store_.nv12) {
                bool ok = false;
                if (SUCCEEDED(ctx_->Map(texY_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                    for (UINT32 yy = 0; yy < h; ++yy)
                        memcpy((uint8_t*)m.pData + (size_t)yy * m.RowPitch,
                               src + (size_t)yy * w, w);
                    ctx_->Unmap(texY_.Get(), 0);
                    ok = true;
                }
                // Chroma plane follows the luma plane and is half height, with one
                // interleaved U,V pair per 2x2 luma block (so still w bytes a row).
                if (ok && SUCCEEDED(ctx_->Map(texUV_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                    const uint8_t* uv = src + (size_t)w * h;
                    for (UINT32 yy = 0; yy < h / 2; ++yy)
                        memcpy((uint8_t*)m.pData + (size_t)yy * m.RowPitch,
                               uv + (size_t)yy * w, w);
                    ctx_->Unmap(texUV_.Get(), 0);
                    lastTick_ = store_.captureTick;
                }
            } else if (SUCCEEDED(ctx_->Map(srcTex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                for (UINT32 yy = 0; yy < h; ++yy)
                    memcpy((uint8_t*)m.pData + (size_t)yy * m.RowPitch,
                           src + (size_t)yy * w * 4, (size_t)w * 4);
                ctx_->Unmap(srcTex_.Get(), 0);
                lastTick_ = store_.captureTick;
            }
        }
    }

    POINT offset{};
    ComPtr<ID3D11Texture2D> tex;
    HRESULT hr = surface_->BeginDraw(nullptr, IID_PPV_ARGS(&tex), &offset);
    if (FAILED(hr)) {
        Sleep(1);
        return;
    }
    if (tex) {
        D3D11_RENDER_TARGET_VIEW_DESC rvd{};
        rvd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        rvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11RenderTargetView> rtv;
        if (SUCCEEDED(device_->CreateRenderTargetView(tex.Get(), &rvd, &rtv))) {
            ctx_->UpdateSubresource(cb_.Get(), 0, nullptr, &chroma_, 0, 0);
            ID3D11RenderTargetView* r = rtv.Get();
            ctx_->OMSetRenderTargets(1, &r, nullptr);
            // BeginDraw may hand back a shared atlas texture: draw only into the
            // rectangle it assigned us, never clear the whole surface.
            D3D11_VIEWPORT vp{};
            vp.TopLeftX = (float)offset.x;
            vp.TopLeftY = (float)offset.y;
            vp.Width = (float)width_;
            vp.Height = (float)height_;
            vp.MaxDepth = 1.0f;
            ctx_->RSSetViewports(1, &vp);
            ctx_->IASetInputLayout(nullptr);
            ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx_->VSSetShader(vs_.Get(), nullptr, 0);
            ctx_->PSSetShader(ps_.Get(), nullptr, 0);
            ctx_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
            // Slot 0 = BGRA, slots 1/2 = NV12 luma/chroma, matching shaders.hlsl.
            ID3D11ShaderResourceView* srvs[3] = {srv_.Get(), srvY_.Get(), srvUV_.Get()};
            ctx_->PSSetShaderResources(0, 3, srvs);
            ctx_->Draw(3, 0);
            ID3D11RenderTargetView* nullrtv = nullptr;
            ctx_->OMSetRenderTargets(1, &nullrtv, nullptr);
            ctx_->Flush();
        }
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
