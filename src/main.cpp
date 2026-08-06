#include "capture.h"
#include "renderer.h"

#include <cstdio>
#include <cstdlib>
#include <shellapi.h>

#define HOTKEY_QUIT 1

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // WS_EX_TRANSPARENT alone still lets the window answer hit tests, so it ends up
    // owning WM_SETCURSOR and freezes the pointer shape over the whole screen.
    // HTTRANSPARENT hands every hit test to the window underneath instead.
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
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
    // Defaults are the settings this machine was tuned to; running with no
    // arguments should give the same result as the tuned command line did.
    int targetFps = 240;
    ChromaCB chroma;
    if (argc > 1) deviceIndex = _wtoi(argv[1]);
    if (argc > 2) outputIndex = (UINT)_wtoi(argv[2]);
    if (argc > 3) targetFps = _wtoi(argv[3]);
    if (argc > 4) chroma.blackThreshold = (float)_wtof(argv[4]);
    if (argc > 5) chroma.blackSoftness = (float)_wtof(argv[5]);
    // Capture size is worth overriding: matching the source exactly stops the
    // capture card from doing its own frame-rate/scaling conversion, which is
    // buffering we cannot see or control from here.
    int capWidth = 1920, capHeight = 1080;
    if (argc > 7) {
        capWidth = _wtoi(argv[6]);
        capHeight = _wtoi(argv[7]);
    }

    // Only allocate a console when we have neither an inherited one nor an explicit
    // redirection, so `overlay-compositor.exe > log.txt` actually captures output.
    if (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_UNKNOWN) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) AllocConsole();
        FILE* con = nullptr;
        freopen_s(&con, "CONOUT$", "w", stdout);
        freopen_s(&con, "CONOUT$", "w", stderr);
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("overlay-compositor | usage: %ls [captureDeviceIndex] [monitorIndex] [captureFps] "
           "[blackThr] [blackSoft] [capWidth capHeight]\n"
           "quit: Ctrl+Alt+Q\n",
           argc > 0 ? argv[0] : L"overlay-compositor.exe");

    FrameStore store;
    Capture capture(store);
    if (!capture.init(deviceIndex, capWidth, capHeight, targetFps)) {
        printf("capture init failed (device index %d)\n", deviceIndex);
        return 1;
    }
    printf("capture: %ux%u @ %d fps\n", store.width, store.height, capture.captureFps());

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"DesktopOverlayHelperWindow";
    // No class cursor: a click-through overlay must never influence the pointer
    // shape, or it overrides the cursor of whatever window is really underneath.
    wc.hCursor = nullptr;
    RegisterClassExW(&wc);

    // WS_EX_LAYERED is what actually removes the window from input consideration:
    // cursor visibility is tracked per process, so without it the overlay stays the
    // window under the pointer and forces the arrow back on over a game that hid it.
    // WS_EX_NOREDIRECTIONBITMAP drops the GDI redirection surface, so the window has
    // nothing for SetLayeredWindowAttributes to flatten and DirectComposition's
    // per-pixel alpha (the black key) survives.
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_LAYERED |
                                    WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE |
                                    WS_EX_TOOLWINDOW,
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
