#include "capture.h"
#include "renderer.h"

#include <cstdio>
#include <cstdlib>
#include <shellapi.h>

#define HOTKEY_QUIT 1

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_HOTKEY && wParam == HOTKEY_QUIT) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int deviceIndex = 0;
    UINT outputIndex = 0;
    int targetFps = 144;
    ChromaCB chroma;
    if (argc > 1) deviceIndex = _wtoi(argv[1]);
    if (argc > 2) outputIndex = (UINT)_wtoi(argv[2]);
    if (argc > 3) targetFps = _wtoi(argv[3]);
    if (argc > 4) chroma.blackThreshold = (float)_wtof(argv[4]);
    if (argc > 5) chroma.blackSoftness = (float)_wtof(argv[5]);

    AllocConsole();
    FILE* con = nullptr;
    freopen_s(&con, "CONOUT$", "w", stdout);
    printf("overlay-compositor | usage: %ls [captureDeviceIndex] [monitorIndex] [captureFps] "
           "[blackThr] [blackSoft]\n"
           "quit: Ctrl+Alt+Q\n",
           argc > 0 ? argv[0] : L"overlay-compositor.exe");

    FrameStore store;
    Capture capture(store);
    if (!capture.init(deviceIndex, 1920, 1080, targetFps)) {
        printf("capture init failed (device index %d)\n", deviceIndex);
        return 1;
    }
    printf("capture: %ux%u @ %d fps\n", store.width, store.height, capture.captureFps());

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"DesktopOverlayHelperWindow";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TRANSPARENT |
                                    WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                wc.lpszClassName, L"Desktop Overlay Helper",
                                WS_POPUP, 0, 0, 320, 240, nullptr, nullptr,
                                hInstance, nullptr);
    if (!hwnd) {
        printf("window creation failed\n");
        return 1;
    }

    RegisterHotKey(hwnd, HOTKEY_QUIT, MOD_CONTROL | MOD_ALT, 'Q');

    Renderer renderer(store);
    if (!renderer.init(hwnd, outputIndex)) {
        printf("renderer init failed (monitor index %u)\n", outputIndex);
        return 1;
    }
    renderer.setChroma(chroma);
    if (!capture.start()) return 1;

    printf("running... (overlay is click-through, Ctrl+Alt+Q to quit)\n");
    renderer.run();
    capture.stop();
    return 0;
}
