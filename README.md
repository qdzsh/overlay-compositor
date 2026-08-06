# overlay-compositor

A low-latency, click-through desktop overlay compositor for Windows. It captures a video signal (e.g. from a secondary PC via an AVerMedia capture card), removes a pure-black background using GPU chroma-keying, and composites the remaining content as a transparent, always-on-top overlay over the main desktop.

Think of it as a software equivalent of a hardware video compositor (DMA-fuser style) for legitimate use: information overlays, dashboards, telemetry, or any content keyed out of a black background — rendered over your main screen without blocking any mouse or keyboard input.

## Features

- **Click-through overlay**: the overlay never receives focus and never owns the pointer — mouse clicks, cursor shape and keyboard input all belong to the application underneath. This needs `WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_NOACTIVATE`, a `WM_NCHITTEST` that answers `HTTRANSPARENT`, and no class cursor; drop any one of them and the overlay starts stealing the cursor from full-screen apps.
- **Always on top**: stays above every other window (`WS_EX_TOPMOST`), hidden from taskbar / Alt-Tab (`WS_EX_TOOLWINDOW`).
- **Black background removal**: pure-black pixels become fully transparent via a GPU pixel shader with soft-edged (feathered) keying. Only black is keyed — everything else passes through untouched. `WS_EX_NOREDIRECTIONBITMAP` drops the GDI redirection surface so DirectComposition's per-pixel alpha survives.
- **High refresh output**: renders through DirectComposition, which syncs to the main monitor's refresh rate (up to 400 Hz+ on Windows 11).
- **Low-latency pipeline**: Media Foundation `IMFSourceReader` with `MF_LOW_LATENCY` set on the *reader attributes*, NV12 handed to the GPU untouched, double-buffered latest-frame-wins delivery, GPU-side colour conversion and keying.
- **Native mode negotiation**: enumerates every mode the capture card actually offers and picks the best one — largest frame that fits the requested size, then closest to the requested FPS, preferring NV12 so colour conversion stays on the GPU. Nothing is forced, so an unsupported request can never fail the whole init.
- **Single self-contained exe**: the shader source is embedded as an `RCDATA` resource, so the binary ships alone with no loose files beside it.
- **Zero-config run**: the built-in defaults are the tuned ones (1920x1080 @ 240 fps). CLI arguments exist only for overrides.

## Hardware requirements

- **Capture card**: any UVC-compatible card (developed against AVerMedia GC553G2, which delivers 1920x1080 @ 240 fps NV12 over USB 3). **Use the cable that came with the card** — a USB 2.0-only Type-C cable will connect and work, but silently restricts the card to something like 720p30.
- **Source PC**: renders the overlay content on a pure-black background at its own refresh. The source's own output rate is the real ceiling on freshness: if it outputs 60 Hz, `unique` stays at 60 no matter what the card captures.
- **Main PC**: Windows 10/11. **Windows 11 is recommended** — the desktop compositor (DWM) can present at 400 Hz+; some Windows 10 builds cap DWM around 360 Hz.

## How it works

```
[Source PC HDMI] -> [Capture card] -> Media Foundation (IMFSourceReader, low latency)
                                          |
                                          v                       (GPU)
                              NV12 double buffer ----------> Pixel shader
                            (raw, no CPU conversion)     YUV -> RGB, then
                                          |              removes black background
                                          v
                              DirectComposition surface
                                          |   premultiplied alpha blend
                                          v
                        Main monitor overlay (click-through, topmost)
```

- A capture thread reads samples with `IMFSourceReader` and publishes to a double buffer (latest-frame-wins — old frames are dropped, never queued). NV12 is copied in raw; only YUY2 sources still need a CPU conversion to BGRA.
- NV12 is uploaded as two textures — an `R8_UNORM` luma plane and a half-size `R8G8_UNORM` chroma plane — and the shader does the BT.601 limited-range conversion. This is what makes 1080p240 possible: a scalar CPU conversion cost ~3.7 ms per frame against a 4.16 ms budget, which permanently backed up the Media Foundation queue.
- A render thread presents at the monitor refresh rate through DirectComposition, which alpha-blends the overlay with the desktop natively (zero-copy GPU blend). Uploads are skipped when the capture timestamp has not changed.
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

`build\Release\overlay-compositor.exe` is the whole deliverable — the shader is compiled into it as a resource, so nothing else needs to travel with it.

## Usage

Run it with no arguments. The defaults are the tuned ones and every argument below is an override.

```
overlay-compositor.exe [captureDeviceIndex] [monitorIndex] [captureFps] [blackThr] [blackSoft] [capWidth capHeight]
```

| Arg | Default | Description |
|---|---|---|
| `captureDeviceIndex` | 0 | Index of the video capture device (0, 1, 2...). Increase if init fails. |
| `monitorIndex` | 0 | Index of the monitor where the overlay appears. |
| `captureFps` | 240 | Desired capture frame rate. The closest rate the card actually offers is chosen; nothing is forced. |
| `blackThr` | 0.01 | Black key threshold (0..1). Pure black is ~0. Increase only if the background is not perfectly black. |
| `blackSoft` | 0.01 | Feather/softness of the key edge to avoid hard fringes. |
| `capWidth capHeight` | 1920 1080 | Upper bound on capture size — must be given as a pair. Matching the source exactly stops the card from doing its own scaling/frame-rate conversion, which is buffering this program cannot see or control. |

### Example

```powershell
# Defaults: device 0, monitor 0, 1920x1080 @ 240 fps, pure-black keying
.\overlay-compositor.exe

# Second capture device, overlay on the second monitor, 144 fps
.\overlay-compositor.exe 1 1 144
```

**Exit:** press `Ctrl+Alt+Q` (the overlay itself cannot receive input by design).

The console reports every 2 s, from the capture thread and the render thread respectively:
```
capture <fps> | unique <fps> | readwait avg <ms> | convert avg <ms>
present <fps> | pipeline latency avg <ms> min <ms> max <ms>
```

- `unique` counts frames whose luma plane differs from the previous one. It drops toward zero when the source screen is simply static — that is not a fault.
- `readwait` is the time spent blocked in `ReadSample`. A healthy pipeline waits several ms here; a value near zero means frames are already queued up and the display is running behind the source.

### Tuning quick reference

| Symptom | Fix |
|---|---|
| Faint grey residue left on the background | Raise `blackThr` (0.01 → 0.05 → 0.10) |
| Dark overlay content fades out | Lower `blackThr` |
| Hard fringe around content edges | Raise `blackSoft` |
| Overlay appears on the wrong screen | Change `monitorIndex` |
| `capture init failed` | Increase `captureDeviceIndex` |
| Card only offers low modes (e.g. 720p30) | Check the cable, not the code — a USB 2.0-only Type-C cable will silently limit a USB 3 card. The startup log prints every mode the card offered. |
| `readwait` near 0 and picture lags behind | The source is delivering faster than the pipeline drains; lower `captureFps` or match `capWidth capHeight` to the source exactly |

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
    ├── main.cpp        # entry point, defaults/CLI overrides, click-through window, hotkey exit
    ├── capture.h/.cpp  # Media Foundation capture: mode negotiation, NV12 passthrough, YUY2 -> BGRA
    ├── renderer.h/.cpp # adapter selection, DirectComposition surface, GPU convert + key, stats
    ├── shaders.hlsl    # VS/PS: NV12 -> RGB and luma-based black keying with soft edge
    ├── resource.rc.in  # version info, manifest, and the embedded shader resource
    └── app.manifest    # asInvoker, Win10+ support, Per-Monitor V2 DPI
```

## License

This project is provided as-is. Feel free to use and modify it for your own legitimate overlay purposes.
