#pragma once

#include <windows.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

struct FrameStore {
    // Holds raw NV12 (Y plane then interleaved UV) when nv12 is set, otherwise
    // BGRA. NV12 is passed straight to the GPU, which does the colour conversion.
    std::array<std::vector<uint8_t>, 2> frame;
    UINT32 width = 0;
    UINT32 height = 0;
    bool nv12 = false;
    std::mutex mtx;
    int writeIdx = 0;
    int64_t captureTick = 0;
};

class Capture {
public:
    explicit Capture(FrameStore& store);
    ~Capture();

    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;

    bool init(int deviceIndex, int width = 0, int height = 0, int targetFps = 0);
    bool start();
    void stop();
    int captureFps() const { return captureFps_; }

private:
    void run();
    bool storeNv12(const BYTE* data, size_t len);
    bool convertYuy2(const BYTE* data, size_t len);

    FrameStore& store_;
    Microsoft::WRL::ComPtr<IMFMediaSource> source_;
    Microsoft::WRL::ComPtr<IMFSourceReader> reader_;
    GUID subType_ = {};
    int captureFps_ = 0;
    bool lastWasDuplicate_ = false;
    std::thread thread_;
    std::atomic<bool> running_{false};
};
