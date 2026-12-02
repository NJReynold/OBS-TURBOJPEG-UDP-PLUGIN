# OBS TurboJPEG UDP Stream

An OBS plugin and matching receiver for ultra-high-frame-rate IP streaming over UDP using TurboJPEG.

This project is built around one goal:

- stream `1920x1080` at up to `240 FPS`
- keep latency low by always favoring the newest frame
- preserve high visual quality from the OBS capture source

In practice, the intended operating point is `1080p240` with JPEG quality in the `95-99` range, which is meant to keep the preview visually very close to the original OBS output while still staying fast enough for real-time use. A good shorthand for the project goal is:

- `1080p240`
- roughly `95%` visual fidelity to the captured source
- low-latency transport over UDP

## What It Is

This repo contains two pieces:

- `sender/`
  An OBS plugin that adds a dock UI for configuring destination IP, port, resolution, frame rate and codec. JPEG mode uses TurboJPEG; H.264 mode uses an installed OBS encoder, including hardware encoders when available.
- `receiver/`
  A Windows app that listens for those packets, rebuilds the frame, decodes it with TurboJPEG, and displays the live preview in a Direct3D window.

## How It Works

### Normal Mode

1. OBS gives the plugin raw `I420` frames.
2. The sender keeps only the latest available frame.
3. That frame is encoded into one JPEG with TurboJPEG.
4. The sender transmits one metadata packet plus the JPEG data packets over UDP.
5. The receiver reassembles the JPEG, decodes it back to `I420`, uploads it to D3D11 textures, and renders it.

### Turbo Mode

Turbo mode is designed to push frame rate higher by parallelizing the JPEG work for the newest frame.

Instead of encoding one full-frame JPEG, the sender splits the frame into two horizontal slices and encodes them in parallel.

![Receiver Preview](assets/diagram.png)

Why this helps:

- the sender can compress the newest frame using multiple CPU threads
- the receiver can decode the slices in parallel
- the pipeline stays focused on freshness instead of trying to preserve every frame

### H.264 Mode

H.264 mode uses an installed OBS H.264 encoder selected in the dock. The plugin offers OBS-provided hardware encoders as well as software encoders such as x264. The x264 option is configured for its `ultrafast` preset, `zerolatency` tune and a one-second keyframe interval. Receiver feedback carries decoded frame rate, decode duration, dropped frames and the last completed frame ID; the sender lowers bitrate when feedback indicates sustained queueing or missing acknowledgements.

The receiver drops stale pending access units. If it has to skip predictive H.264 frames, it waits for the next keyframe before resuming decode, so a dropped reference frame cannot corrupt subsequent output.

## Why `I420`

The sender captures in `I420` because TurboJPEG natively supports planar `4:2:0` YUV well. That keeps the path efficient:

- no RGB conversion
- direct `I420 -> TurboJPEG -> I420` workflow

That is one of the main reasons this project can target `1080p240` in the first place.

## Newest-Frame-Wins Design

This project is not trying to guarantee delivery of every encoded frame.

Instead, both sides are designed around low delay:

- older frames are dropped if newer ones are available
- the sender always prioritizes the latest captured frame
- the receiver always prioritizes the newest complete frame

That makes it much better suited for live preview than for archival recording.

## Project Layout

```text
obs-turbojpeg-plugin/
├─ build.bat
├─ sender/
│  ├─ CMakeLists.txt
│  ├─ buildspec.json
│  ├─ cmake/
│  ├─ deps/
│  └─ src/
│     ├─ plugin-main.cpp
│     ├─ obs_frame_capture.cpp / .hpp
│     ├─ stream_frame_types.hpp
│     ├─ turbojpeg_encoder.cpp / .hpp
│     ├─ udp_packet_sender.cpp / .hpp
│     ├─ udp_stream_dock.cpp / .hpp
│     ├─ udp_stream_protocol.hpp
│     └─ udp_stream_sender.cpp / .hpp
└─ receiver/
   ├─ CMakeLists.txt
   └─ udp_jpeg_receiver.cpp
```

## Sender Source Map

- `plugin-main.cpp`
  OBS module registration and dock registration.
- `udp_stream_dock.*`
  OBS dock UI: IP, port, Turbo checkbox, start/stop, status text.
- `obs_frame_capture.*`
  Raw frame capture from OBS in `I420`.
- `turbojpeg_encoder.*`
  TurboJPEG encode helpers for full-frame and slice encoding.
- `udp_packet_sender.*`
  UDP socket send path and packetization.
- `udp_stream_sender.*`
  Top-level sender coordinator.
  This is where normal mode vs Turbo mode behavior is orchestrated.
- `udp_stream_protocol.hpp`
  Wire protocol shared by sender and receiver.

## Receiver Source Map

- `udp_jpeg_receiver.cpp`
  UDP receive loop, frame reassembly, Turbo slice decode workers, D3D11 rendering, and receiver UI.

## Build Requirements

### OS

- Windows x64

### Toolchain

- Visual Studio 2026 with C++ desktop tools
- CMake `3.28+`
- OBS Studio `33.0.3` (the sender builds against the pinned OBS source and dependencies in `sender/buildspec.json`; it does not use the installed app to compile)

### TurboJPEG

The project expects a static TurboJPEG library in:

- `sender/deps/turbojpeg-static.lib`

## How To Build

From the repo root:

```powershell
.\build.bat
```

That script:

1. deletes and recreates `build/`
2. configures the sender into `build/sender`
3. configures the receiver into `build/receiver`
4. builds both in `Release`

Final outputs are written to:

- `build/Release/sender/obs-udpjpeg-stream.dll`
- `build/Release/receiver/udp-jpeg-receiver.exe`

Generated solutions are written to:

- `build/sender/obs-udpjpeg-stream.sln`
- `build/receiver/udp-jpeg-receiver.sln`

## How To Use

### Sender

1. Run `cmake --install build/sender --config Release` to install the plugin into `%ProgramData%\obs-studio\plugins\obs-udpjpeg-stream\` using OBS 33's preferred Windows plugin layout.
2. Open OBS.
3. Open the dock named `OBS TURBOJPEG`.
4. Enter the receiver IPv4 address and UDP port.
5. Optionally enable `Turbo`.
6. Click `Start`.

The dock shows:

- capture FPS
- encode FPS
- UDP sent FPS and average send duration
- UDP send errors
- H.264 mode: encode FPS, UDP FPS, send duration, bitrate and output errors

The dock can cap frame rate and output width. JPEG mode also exposes JPEG quality and can adapt frame rate and quality from receiver feedback. H.264 mode exposes bitrate; adaptive mode adjusts bitrate when the receiver reports congestion. OBS only permits changing an H.264 encoder's frame-rate divisor while the encoder is stopped, so the selected H.264 frame rate stays fixed during a stream.

### Receiver

1. Run `udp-jpeg-receiver.exe`.
2. Enter the UDP port.
3. Click `Start`.
4. A render window named `Receiver` opens.
5. The render window title shows:
   `Receive <fps> | Decode <fps>`

## Performance Notes

This project is tuned for high frame rate LAN preview, not internet streaming.

Important points:

- Turbo mode uses two slice encoders and two slice decode workers
- the sender keeps a bounded UDP send queue to limit kernel-buffered delay
- the receiver prioritizes the newest complete frame and decodes outside the packet receive loop
- UDP packet payloads are kept conservative to avoid fragmentation problems
- `I420` is used specifically because it fits TurboJPEG’s efficient planar `4:2:0` path

If you are trying to hold `1080p240`, the practical tuning knobs are:

- JPEG quality
- Turbo on/off
- OBS output resolution
- CPU single-thread and memory performance

## Limitations

- Windows only
- IPv4 UDP only
- video only, no audio
- designed for low-latency preview, not perfect packet recovery
- assumes a clean local network for best results

## Summary

This project is a purpose-built `OBS -> TurboJPEG -> UDP -> Receiver Preview` pipeline for very high frame rate local streaming.

Its core value is simple:

- `1080p`
- `240 FPS`
- very high visual fidelity
- low-latency newest-frame-only behavior
- Turbo mode for parallel slice encode/decode
