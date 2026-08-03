#include "capture.h"

#include <mfapi.h>

#include <cstdio>

using namespace Microsoft::WRL;

static inline BYTE clampByte(int v) {
    return (BYTE)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

struct DeviceListScope {
    IMFActivate** p = nullptr;
    UINT32 n = 0;
    ~DeviceListScope() {
        if (p) {
            for (UINT32 i = 0; i < n; ++i)
                if (p[i]) p[i]->Release();
            CoTaskMemFree(p);
        }
    }
};

Capture::Capture(FrameStore& store) : store_(store) {}

Capture::~Capture() {
    stop();
    MFShutdown();
}

bool Capture::init(int deviceIndex, int width, int height, int targetFps) {
    HRESULT hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) return false;

    ComPtr<IMFAttributes> attrs;
    if (FAILED(MFCreateAttributes(&attrs, 1))) return false;
    if (FAILED(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                              MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)))
        return false;

    DeviceListScope list;
    hr = MFEnumDeviceSources(attrs.Get(), &list.p, &list.n);
    if (FAILED(hr) || deviceIndex < 0 || deviceIndex >= (int)list.n) return false;

    if (FAILED(MFCreateDeviceSource(list.p[deviceIndex], &source_))) return false;
    if (FAILED(MFCreateSourceReaderFromMediaSource(source_.Get(), nullptr, &reader_)))
        return false;

    const GUID subtypes[] = {MFVideoFormat_NV12, MFVideoFormat_YUY2};
    const int rates[] = {targetFps > 0 ? targetFps : 0, 144, 120, 60, 0};
    bool ok = false;
    for (GUID s : subtypes) {
        for (int r : rates) {
            ComPtr<IMFMediaType> mt;
            if (FAILED(MFCreateMediaType(&mt))) continue;
            if (FAILED(mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video))) continue;
            if (FAILED(mt->SetGUID(MF_MT_SUBTYPE, s))) continue;
            mt->SetUINT32(MF_LOW_LATENCY, TRUE);
            if (width > 0 && height > 0)
                MFSetAttributeSize(mt.Get(), MF_MT_FRAME_SIZE, width, height);
            if (r > 0)
                MFSetAttributeRatio(mt.Get(), MF_MT_FRAME_RATE, r, 1);
            hr = reader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mt.Get());
            if (SUCCEEDED(hr)) {
                subType_ = s;
                captureFps_ = r;
                ok = true;
                break;
            }
        }
        if (ok) break;
    }
    if (!ok) return false;

    ComPtr<IMFMediaType> out;
    if (FAILED(reader_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &out)))
        return false;
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, &w, &h);
    store_.width = w;
    store_.height = h;
    return w > 0 && h > 0;
}

bool Capture::start() {
    if (!reader_) return false;
    running_ = true;
    thread_ = std::thread([this] { run(); });
    return true;
}

void Capture::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

void Capture::run() {
    while (running_) {
        DWORD flags = 0;
        LONGLONG sampleTime = 0;
        ComPtr<IMFSample> sample;
        HRESULT hr = reader_->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                         nullptr, &flags, &sampleTime, &sample);
        if (FAILED(hr)) break;
        if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_STREAMTICK))
            continue;
        if (!sample) continue;

        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) continue;
        BYTE* data = nullptr;
        DWORD len = 0;
        if (FAILED(buffer->Lock(&data, nullptr, &len))) continue;
        bool converted = false;
        if (subType_ == MFVideoFormat_NV12)
            converted = convertNv12(data, len);
        else if (subType_ == MFVideoFormat_YUY2)
            converted = convertYuy2(data, len);
        buffer->Unlock();

        if (converted) {
            LARGE_INTEGER t;
            QueryPerformanceCounter(&t);
            std::lock_guard<std::mutex> lk(store_.mtx);
            store_.writeIdx = 1 - store_.writeIdx;
            store_.captureTick = t.QuadPart;
        }
    }
    running_ = false;
}

bool Capture::convertNv12(const BYTE* data, size_t len) {
    const UINT32 w = store_.width, h = store_.height;
    const size_t ySize = (size_t)w * h;
    if (len < ySize + ySize / 2) return false;
    const BYTE* y = data;
    const BYTE* uv = data + ySize;

    std::vector<uint8_t>& buf = store_.bgra[1 - store_.writeIdx];
    const size_t need = (size_t)w * h * 4;
    if (buf.size() != need) buf.assign(need, 0);
    BYTE* out = buf.data();

    for (UINT32 yy = 0; yy < h; ++yy) {
        const BYTE* yr = y + (size_t)yy * w;
        const BYTE* ur = uv + (size_t)(yy / 2) * w;
        BYTE* orow = out + (size_t)yy * w * 4;
        for (UINT32 xx = 0; xx < w; xx += 2) {
            int y0 = yr[xx], y1 = yr[xx + 1];
            int u = ur[xx] - 128, v = ur[xx + 1] - 128;
            int c0 = (y0 - 16) * 298, c1 = (y1 - 16) * 298;
            orow[xx * 4 + 0] = clampByte((c0 + 516 * u + 128) >> 8);
            orow[xx * 4 + 1] = clampByte((c0 - 100 * u - 208 * v + 128) >> 8);
            orow[xx * 4 + 2] = clampByte((c0 + 409 * v + 128) >> 8);
            orow[xx * 4 + 3] = 255;
            orow[xx * 4 + 4] = clampByte((c1 + 516 * u + 128) >> 8);
            orow[xx * 4 + 5] = clampByte((c1 - 100 * u - 208 * v + 128) >> 8);
            orow[xx * 4 + 6] = clampByte((c1 + 409 * v + 128) >> 8);
            orow[xx * 4 + 7] = 255;
        }
    }
    return true;
}

bool Capture::convertYuy2(const BYTE* data, size_t len) {
    const UINT32 w = store_.width, h = store_.height;
    if (len < (size_t)w * h * 2) return false;

    std::vector<uint8_t>& buf = store_.bgra[1 - store_.writeIdx];
    const size_t need = (size_t)w * h * 4;
    if (buf.size() != need) buf.assign(need, 0);
    BYTE* out = buf.data();

    for (UINT32 yy = 0; yy < h; ++yy) {
        const BYTE* r = data + (size_t)yy * w * 2;
        BYTE* orow = out + (size_t)yy * w * 4;
        for (UINT32 xx = 0; xx < w; xx += 2) {
            int y0 = r[xx * 2], u = r[xx * 2 + 1] - 128;
            int y1 = r[xx * 2 + 2], v = r[xx * 2 + 3] - 128;
            int c0 = (y0 - 16) * 298, c1 = (y1 - 16) * 298;
            orow[xx * 4 + 0] = clampByte((c0 + 516 * u + 128) >> 8);
            orow[xx * 4 + 1] = clampByte((c0 - 100 * u - 208 * v + 128) >> 8);
            orow[xx * 4 + 2] = clampByte((c0 + 409 * v + 128) >> 8);
            orow[xx * 4 + 3] = 255;
            orow[xx * 4 + 4] = clampByte((c1 + 516 * u + 128) >> 8);
            orow[xx * 4 + 5] = clampByte((c1 - 100 * u - 208 * v + 128) >> 8);
            orow[xx * 4 + 6] = clampByte((c1 + 409 * v + 128) >> 8);
            orow[xx * 4 + 7] = 255;
        }
    }
    return true;
}
