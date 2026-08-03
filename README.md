# overlay-compositor

A low-latency, click-through desktop overlay compositor for Windows. It captures a video signal (e.g. from a secondary PC via an AVerMedia capture card), removes a pure-black background using GPU chroma-keying, and composites the remaining content as a transparent, always-on-top overlay over the main desktop.

Think of it as a software equivalent of a hardware video compositor (DMA-fuser style) for legitimate use: information overlays, dashboards, telemetry, or any content keyed out of a black background — rendered over your main screen without blocking any mouse or keyboard input.

## Features

- **Click-through overlay**: the overlay never receives focus — mouse clicks and keyboard input pass straight through to the application underneath (`WS_EX_TRANSPARENT | WS_EX_NOACTIVATE`).
- **Always on top**: stays above every other window (`WS_EX_TOPMOST`), hidden from taskbar / Alt-Tab (`WS_EX_TOOLWINDOW`).
- **Black background removal**: pure-black pixels become fully transparent via a GPU pixel shader with soft-edged (feathered) keying. Only black is keyed — everything else passes through untouched.
- **High refresh output**: renders through DirectComposition, which syncs to the main monitor's refresh rate (up to 400 Hz+ on Windows 11).
- **Low-latency pipeline**: Media Foundation `IMFSourceReader` with `MF_LOW_LATENCY`, double-buffered latest-frame-wins delivery, GPU-side keying, and a 2 s latency report (present fps + avg/min/max pipeline latency).
- **Auto capture rate negotiation**: tries the requested capture FPS (e.g. 144) and falls back to 120 / 60 / default to find the fastest mode the capture card accepts.
- **Zero-config run**: sane defaults, optional CLI tuning for capture FPS and keying tolerance.

## Hardware requirements

- **Capture card**: any UVC-compatible card (developed against AVerMedia GC553G2). USB capture is typically limited to 1080p60/120; use a PCIe card (e.g. AVerMedia Live Gamer 4K GC573) if true 144 Hz+ source freshness is required.
- **Source PC**: renders the overlay content on a pure-black background at its own refresh (e.g. 144 Hz).
- **Main PC**: Windows 10/11. **Windows 11 is recommended** — the desktop compositor (DWM) can present at 400 Hz+; some Windows 10 builds cap DWM around 360 Hz.

## How it works

```
[Source PC HDMI] -> [Capture card] -> Media Foundation (IMFSourceReader, low latency)
                                          |
                                          v                    (GPU)
                               BGRA double buffer ---------> Pixel shader
                                          |            removes black background
                                          v
                              DirectComposition surface
                                          |   premultiplied alpha blend
                                          v
                        Main monitor overlay (click-through, topmost)
```

- A capture thread reads samples with `IMFSourceReader`, converts NV12/YUY2 → BGRA on CPU, and publishes to a double buffer (latest-frame-wins — old frames are dropped, never queued).
- A render thread presents at the monitor refresh rate through DirectComposition, which alpha-blends the overlay with the desktop natively (zero-copy GPU blend).
- The pixel shader computes luma and uses a smoothstep on a small threshold, so pure-black background (luma ≈ 0) becomes fully transparent while everything else is kept.

## Build

### Requirements

- Windows 10/11
- Visual Studio 2022 with the **"Desktop development with C++"** workload (includes CMake)

### Steps

Open a **Developer PowerShell**, then:

```powershell
cd path\to\overlay-compositor
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

The executable and `shaders.hlsl` end up in `build\Release\`.

## Usage

```
overlay-compositor.exe [captureDeviceIndex] [monitorIndex] [captureFps] [blackThr] [blackSoft]
```

| Arg | Default | Description |
|---|---|---|
| `captureDeviceIndex` | 0 | Index of the video capture device (0, 1, 2...). Increase if init fails. |
| `monitorIndex` | 0 | Index of the monitor where the overlay appears. |
| `captureFps` | 144 | Desired capture frame rate; falls back automatically to 120 / 60 / default. |
| `blackThr` | 0.01 | Black key threshold (0..1). Pure black is ~0. Increase only if the background is not perfectly black. |
| `blackSoft` | 0.01 | Feather/softness of the key edge to avoid hard fringes. |

### Example

```powershell
# Default: device 0, monitor 0, capture 144 fps, pure-black keying
.\overlay-compositor.exe 0 0 144
```

**Exit:** press `Ctrl+Alt+Q` (the overlay itself cannot receive input by design).

The console reports every 2 s:
```
present  <fps> | pipeline latency avg <ms> min <ms> max <ms>
```

### Tuning quick reference

| Symptom | Fix |
|---|---|
| Faint grey residue left on the background | Raise `blackThr` (0.01 → 0.05 → 0.10) |
| Dark overlay content fades out | Lower `blackThr` |
| Hard fringe around content edges | Raise `blackSoft` |
| Overlay appears on the wrong screen | Change `monitorIndex` |
| `capture init failed` | Increase `captureDeviceIndex` |

## Latency notes

- **Source freshness** is bounded by the capture card: USB UVC cards typically deliver 1080p60/120, so the overlay content is only as fresh as the capture rate even though it is displayed at the monitor's refresh.
- **Output refresh** is bounded by the monitor (e.g. 400 Hz): every captured frame is presented repeatedly, so motion stays smooth and tear-free.
- Click-through overlays must go through DWM (DirectComposition); this adds a few ms over a fullscreen-exclusive path but is unavoidable for transparency + click-through.

## Reducing anticheat false-positive risk

This is a plain user-mode overlay — no driver, no injection, no game-memory access, no DMA. It should not be flagged by kernel-level anticheats (e.g. Vanguard scans drivers and PCIe devices; a USB capture card is out of scope). The main theoretical risk is a *window heuristic*: an always-on-top, click-through, fullscreen, captionless window looks like an ESP overlay signature.

Mitigations already applied in the code:

- **Standard version resource + manifest**: the binary embeds proper version info, runs as `asInvoker` (never admin), declares Win10+ support and Per-Monitor V2 DPI. It looks like a normal desktop tool, not a hastily compiled utility.
- **Neutral window title/class**: `Desktop Overlay Helper` / `DesktopOverlayHelperWindow`.
- **No admin privileges** requested or needed.

Recommended operational steps:

1. **Sign the binary** — a timestamped Authenticode signature (even a self-signed cert added to the trusted store on your machine) substantially reduces suspicion. Build with:
   ```
   cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DSIGNTOOL="C:\Program Files (x86)\Windows Kits\10\bin\<ver>\x64\signtool.exe"
   cmake --build build --config Release
   ```
   (Use your own code-signing cert; self-signed requires installing the cert on the machine that runs the game.)
2. **Test deliberately before playing ranked** — run the overlay, start a casual match, and watch for warnings/kicks. Every anticheat is a moving black box; only first-hand testing on your account tells you for sure.
3. **Close it when playing games with strict anticheats** (Valorant, etc.) — a ranked account is not worth the risk. The overlay is only useful when you are not in a competitive match anyway.
4. **Never rename the exe to anything cheat-like** or bundle it with cheat tools; association with known-cheat binaries is the fastest way to get flagged.

The residual risk is low but never zero. You are responsible for verifying behavior in your own environment.

## Project structure

```
overlay-compositor/
├── CMakeLists.txt
└── src/
    ├── main.cpp        # entry point, CLI args, window (click-through), hotkey exit
    ├── capture.h/.cpp  # Media Foundation low-latency capture, NV12/YUY2 -> BGRA
    ├── renderer.h/.cpp # DirectComposition surface, GPU keying, present + latency stats
    └── shaders.hlsl    # VS/PS: luma-based black keying with soft edge
```

## License

This project is provided as-is. Feel free to use and modify it for your own legitimate overlay purposes.
