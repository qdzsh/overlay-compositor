#include "capture.h"

#include <mfapi.h>

#include <cmath>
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

    // MF_LOW_LATENCY belongs on the reader, not on the media type.
    ComPtr<IMFAttributes> readerAttrs;
    if (SUCCEEDED(MFCreateAttributes(&readerAttrs, 1)))
        readerAttrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    if (FAILED(MFCreateSourceReaderFromMediaSource(source_.Get(), readerAttrs.Get(),
                                                   &reader_)))
        return false;

    // Never force a resolution the device does not advertise: enumerate what the
    // capture card actually offers and pick the best mode we can decode.
    // Preference: largest frame area first, then highest frame rate (a rate above
    // targetFps is useless, so those are ranked by how close they get to it).
    ComPtr<IMFMediaType> best;
    double bestArea = -1, bestScore = -1e30, bestRate = -1;
    bool bestFits = false, bestIsNv12 = false;
    printf("available capture modes:\n");
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> mt;
        if (FAILED(reader_->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, i, &mt)))
            break;
        GUID sub{};
        if (FAILED(mt->GetGUID(MF_MT_SUBTYPE, &sub))) continue;
        const bool isNv12 = IsEqualGUID(sub, MFVideoFormat_NV12);
        const bool decodable = isNv12 || IsEqualGUID(sub, MFVideoFormat_YUY2);
        UINT32 w = 0, h = 0, num = 0, den = 1;
        MFGetAttributeSize(mt.Get(), MF_MT_FRAME_SIZE, &w, &h);
        MFGetAttributeRatio(mt.Get(), MF_MT_FRAME_RATE, &num, &den);
        const double fps = den ? (double)num / den : 0.0;
        printf("  %s %ux%u @ %.2f fps%s\n", IsEqualGUID(sub, MFVideoFormat_NV12) ? "NV12"
                                            : IsEqualGUID(sub, MFVideoFormat_YUY2) ? "YUY2"
                                                                                   : "other",
               w, h, fps, decodable ? "" : "  (unsupported format, skipped)");
        if (!decodable || w == 0 || h == 0) continue;

        const double area = (double)w * h;
        // Pick the rate nearest the requested one so captureFps is actually
        // authoritative: a source running at a rate the card cannot match forces
        // frame-rate conversion inside the card, and being able to A/B different
        // capture rates is the only way to find which one it handles best.
        const double score = (targetFps > 0) ? -fabs(fps - targetFps) : fps;
        // Frames larger than requested are actively harmful: NV12/YUY2 -> BGRA runs
        // on the CPU, so a 4K source burns four times the work of 1080p only to be
        // scaled back down for the monitor. Prefer the largest frame that still fits
        // inside the request, then the highest usable rate; only if nothing fits do
        // we take the smallest oversized mode.
        const bool fits =
            (width <= 0 || height <= 0) || ((int)w <= width && (int)h <= height);
        bool better;
        if (!best)
            better = true;
        else if (fits != bestFits)
            better = fits;
        else if (area != bestArea)
            better = fits ? (area > bestArea) : (area < bestArea);
        else if (score != bestScore)
            better = score > bestScore;
        else if (isNv12 != bestIsNv12)
            // Same size and rate: NV12 goes straight to the GPU, YUY2 still costs a
            // per-pixel CPU conversion (~5 ms a frame at 1080p).
            better = isNv12;
        else
            better = fps > bestRate;

        if (better) {
            bestArea = area;
            bestScore = score;
            bestRate = fps;
            bestFits = fits;
            bestIsNv12 = isNv12;
            best = mt;
            subType_ = sub;
            captureFps_ = (int)(fps + 0.5);
        }
    }
    if (!best) {
        printf("no NV12/YUY2 capture mode offered by this device\n");
        return false;
    }

    hr = reader_->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr,
                                      best.Get());
    if (FAILED(hr)) {
        printf("SetCurrentMediaType failed: 0x%08lX\n", hr);
        return false;
    }
    if (width > 0 && height > 0 && (bestArea < (double)width * height))
        printf("note: device tops out below the requested %dx%d\n", width, height);

    ComPtr<IMFMediaType> out;
    if (FAILED(reader_->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &out)))
        return false;
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(out.Get(), MF_MT_FRAME_SIZE, &w, &h);
    store_.width = w;
    store_.height = h;
    store_.nv12 = IsEqualGUID(subType_, MFVideoFormat_NV12);
    // NV12 chroma is subsampled 2x2, so odd dimensions have no valid plane layout.
    if (store_.nv12 && ((w & 1) || (h & 1))) {
        printf("NV12 requires even dimensions, got %ux%u\n", w, h);
        return false;
    }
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
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    LARGE_INTEGER statsStart;
    QueryPerformanceCounter(&statsStart);
    double waitSum = 0, convSum = 0;
    long frames = 0, uniqueFrames = 0;

    while (running_) {
        DWORD flags = 0;
        LONGLONG sampleTime = 0;
        ComPtr<IMFSample> sample;
        LARGE_INTEGER t0;
        QueryPerformanceCounter(&t0);
        HRESULT hr = reader_->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                         nullptr, &flags, &sampleTime, &sample);
        LARGE_INTEGER t1;
        QueryPerformanceCounter(&t1);
        // Time actually blocked waiting for the device. If this is ~0 the reader is
        // handing back frames that were already queued, i.e. we are behind the
        // source and every queued frame is pure added latency.
        waitSum += (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart;
        if (FAILED(hr)) break;
        if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_STREAMTICK))
            continue;
        if (!sample) continue;

        ComPtr<IMFMediaBuffer> buffer;
        if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) continue;
        BYTE* data = nullptr;
        DWORD len = 0;
        if (FAILED(buffer->Lock(&data, nullptr, &len))) continue;
        LARGE_INTEGER c0;
        QueryPerformanceCounter(&c0);
        bool converted = false;
        if (subType_ == MFVideoFormat_NV12)
            converted = storeNv12(data, len);
        else if (subType_ == MFVideoFormat_YUY2)
            converted = convertYuy2(data, len);
        buffer->Unlock();
        LARGE_INTEGER c1;
        QueryPerformanceCounter(&c1);
        convSum += (double)(c1.QuadPart - c0.QuadPart) * 1000.0 / freq.QuadPart;

        if (converted) {
            std::lock_guard<std::mutex> lk(store_.mtx);
            store_.writeIdx = 1 - store_.writeIdx;
            // Stamp when the frame ARRIVED, not when conversion finished, so the
            // reported pipeline latency actually includes our own processing cost.
            store_.captureTick = t1.QuadPart;
        }

        ++frames;
        if (converted && !lastWasDuplicate_) ++uniqueFrames;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        double elapsed = (double)(now.QuadPart - statsStart.QuadPart) * 1000.0 / freq.QuadPart;
        if (elapsed >= 2000.0 && frames > 0) {
            printf("capture %5.1f fps | unique %5.1f fps | readwait avg %6.3f ms | "
                   "convert avg %6.3f ms\n",
                   frames * 1000.0 / elapsed, uniqueFrames * 1000.0 / elapsed,
                   waitSum / frames, convSum / frames);
            waitSum = convSum = 0;
            frames = uniqueFrames = 0;
            statsStart = now;
        }
    }
    running_ = false;
}

// NV12 goes to the GPU untouched: the pixel shader does YUV -> RGB for free, so
// the capture thread only pays one 3.1 MB memcpy per frame instead of a scalar
// per-pixel conversion that could not keep up with 240 fps.
bool Capture::storeNv12(const BYTE* data, size_t len) {
    const UINT32 w = store_.width, h = store_.height;
    const size_t need = (size_t)w * h * 3 / 2;
    if (len < need) return false;

    std::vector<uint8_t>& buf = store_.frame[1 - store_.writeIdx];
    if (buf.size() != need) buf.assign(need, 0);
    memcpy(buf.data(), data, need);

    // Consecutive frames alternate between the two slots, so the other slot still
    // holds the previous frame: comparing luma tells us how many arriving frames
    // carry new content versus how many the card duplicated to pad its output rate.
    const std::vector<uint8_t>& prev = store_.frame[store_.writeIdx];
    const size_t ySize = (size_t)w * h;
    lastWasDuplicate_ = prev.size() == need && memcmp(buf.data(), prev.data(), ySize) == 0;
    return true;
}

bool Capture::convertYuy2(const BYTE* data, size_t len) {
    const UINT32 w = store_.width, h = store_.height;
    if (len < (size_t)w * h * 2) return false;

    std::vector<uint8_t>& buf = store_.frame[1 - store_.writeIdx];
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
