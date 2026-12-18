# Screen Recorder (Python and C++20)

A multi-threaded screen recording application for Windows built with Python. The project uses a WebView-based UI and supports screen capture, audio recording, and post-processing with FFmpeg.

---

## Features

-   Screen recording (full screen or selected area)
    
-   Area selection using a built-in selector tool
    
-   Microphone recording (optional)
    
-   System audio recording (optional)
    
-   Multi-threaded architecture:
    
    -   Screen capture thread (takes screenshots)
    -   Frame processing/writing thread
    -   Logging thread (frame drops, timing, performance)
    -   Microphone recording thread
    -   System audio recording thread
-   Performance logging (FPS, dropped frames, timing)
    
-   Web-based UI using WebView
    
-   Save recordings to a selected directory
    
-   FFmpeg integration for:
    
    -   Combining audio & video
    -   Converting to desired formats

---

## Project Structure

-   `main.py` → used for debugging and development
    
-   `recorder.py` → used for building the `.exe` version by `build.py`
    
-   `web/` → UI (HTML, CSS, JavaScript)
    
-   core modules:
    
    -   `native/` and `NativeRecorder.py`
    -   `ScreenRecord.py`
    -   `RecordManager.py`
    -   `SystemRecord.py`
    -   `LogManager.py`
    -   `UXManager.py`
    -   `DirManager.py`

---

## Windows 10/11 x64 setup

Use x64 Python and a writable application directory. In PowerShell, install Visual Studio 2022 Build Tools with MSVC, the Windows SDK and CMake if missing.

```powershell
winget install -e --id Microsoft.VisualStudio.2022.BuildTools --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended --add Microsoft.VisualStudio.Component.VC.CMake.Project"
```

Open Developer PowerShell for VS 2022 in the repository root.

```powershell
python -m pip install -r requirements.txt
cl
cmake --version
```

The ignored `ffmpeg/` directory needs a matching x64 shared FFmpeg SDK. The development tree uses FFmpeg 8 (avcodec 62). Keep headers, import libraries and runtime DLLs from the same package. For a fresh checkout without this directory, one source is BtbN's GPL shared build. Review the build's license and redistribution requirements before shipping binaries.

```powershell
$release = Invoke-RestMethod https://api.github.com/repos/BtbN/FFmpeg-Builds/releases/latest
$asset = $release.assets | Where-Object name -Like 'ffmpeg-n8*-latest-win64-gpl-shared-*.zip' | Select-Object -First 1
if (!$asset) { throw "No FFmpeg 8 shared build in this release" }
$package = [IO.Path]::GetFileNameWithoutExtension($asset.name)
Invoke-WebRequest $asset.browser_download_url -OutFile "$package.zip"
Expand-Archive "$package.zip" -DestinationPath .
Rename-Item $package ffmpeg
```

Check for `ffmpeg/include/libavcodec/avcodec.h`, `ffmpeg/lib/avcodec.lib` and `ffmpeg/bin/ffmpeg.exe`. The library also needs avformat, avutil and swscale. Keep the DLLs in `bin`. The CLI encoder list shows compile-time support. Driver and device availability are checked when opening each encoder.

```powershell
.\ffmpeg\bin\ffmpeg.exe -hide_banner -encoders | Select-String 'h264|libx264|vp9|theora|opus|vorbis'
cmake -S native -B native/build -G "Visual Studio 17 2022" -A x64 -DRECORDER_TESTS=ON
cmake --build native/build --config Release
ctest --test-dir native/build -C Release --output-on-failure
$env:PATH = "$PWD\ffmpeg\bin;$env:PATH"
python -m unittest discover -s tests -v
python main.py
```

The synthetic C++ tests exercise conversion, encoding, draining, duplicate frames and a simulated device failure. Python tests use device mocks and run real exports when both FFmpeg and ffprobe are on PATH. The test suite uses Python 3.11 or later.

## Packaging

`python build.py` builds the Release DLL and packages the app with PyInstaller. The app searches `ffmpeg/bin/recorder_engine.dll` beside the executable and then `native/build/Release/recorder_engine.dll` in development. Each DLL needs its matching FFmpeg runtime alongside it. Use `python build.py --python-only` for the existing Python capture path. Both packages require the FFmpeg CLI for export.

## Recording and recovery

The native path replaces MSS, the non-contiguous three-channel NumPy view, OpenCV MJPEG compression and the subsequent MP4 transcode. The original 30-frame queue can retain about 237 MiB of BGRA data at 1080p. A 1080p60 full-frame read alone moves about 475 MiB/s.

* Desktop Duplication copies the requested rectangle into one D3D11 staging texture. swscale reads mapped rows directly into NV12 frames. There is still a GPU readback, CPU conversion and a hardware upload when using a GPU encoder. Map stalls and conversion remain potential limits at high resolutions.
* One capture thread feeds a four-sample queue. A writer uses monotonic frame slots and repeats the last image across gaps. Under pressure a newer update replaces the pending tail. The encoder tries H.264 NVENC, AMF, QSV and libx264 in that order. The selected encoder and final counters appear in `app.log`.
* The C interface in `native/engine.h` supports one session. Serialize calls, supply a fresh UTF-8 output path and always call stop before unloading. An error string is valid until the next start or stop. Device loss or a display mode change ends capture. The writer attempts to finalize the partial file and reports the error at stop. Start a new recording to recreate the device.
* Native capture accepts even dimensions on one unrotated output, in physical desktop pixels, at 1–240 requested FPS. A spanning virtual desktop, odd region, unavailable DLL or failed native initialization uses Python MJPEG/AVI. A missing hardware overlay cursor may be absent from DXGI frames.
* Python continues to capture microphone and system audio independently. Export pads delayed native audio starts using the first PortAudio sample time relative to DLL startup. Clock drift and input driver timing can still affect synchronization. H.264 is copied into MP4 with optional AAC. Python MJPEG is transcoded to H.264. WebM uses VP9/Opus and Ogg uses Theora/Vorbis. Failed processing leaves source files under `capture/` for recovery.

## Measuring capture

Run on a changing desktop with a refresh rate at least as high as the test rate. Use a fresh output name each time. The arguments are path, left, top, width, height, FPS and seconds. Use only rectangles that fit the display.

```powershell
$bench = ".\native\build\Release\bench.exe"
& $bench hd.mp4 0 0 1920 1080 60 30
& $bench qhd.mp4 0 0 2560 1440 60 30
& $bench fast.mp4 0 0 1920 1080 120 30
& $bench uhd.mp4 0 0 3840 2160 60 30
.\ffmpeg\bin\ffprobe.exe -v error -count_frames -show_entries stream=codec_name,nb_read_frames,duration hd.mp4
```

| Counter | Meaning |
| --- | --- |
| captured | Acquired desktop presentations, excluding pointer-only events |
| encoded | H.264 packets successfully submitted to the muxer, including repeats |
| dropped | Missed scheduler slots plus discarded captured updates |
| duplicated | Repeated frames submitted for static intervals or gaps |
| coalesced | Additional presentations combined by DXGI between acquisitions |
| elapsed_us | Recording wall time until stop, excluding encoder drain |

Report capture/s, encoded/s including drain, the encoder, display refresh rate and all counters. For a successful run, use (encoded − duplicated) / elapsed seconds to estimate delivered updates per second. Static desktops naturally yield many duplicates. Check file duration and frame count separately. A nominal stream rate alone cannot validate throughput. Also test a static screen, region selection, switching display modes, repeated sessions, preview, export failure and a visible clap with audio.

## License

MIT License
