# Screen Recorder (Python and C++20)

A multi-threaded screen recording application for Windows built with Python. The project uses a WebView-based UI and supports screen capture, audio recording, and post-processing with FFmpeg.

---

## Features

-   Screen recording (full screen or selected area)
    
-   Area selection using a built-in selector tool
    
-   Microphone recording (optional)
    
-   System audio recording (optional)
    
-   Multi-threaded architecture:
    
    -   DXGI capture thread
    -   Readback and frame conversion thread
    -   Encoding and MP4 writing thread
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

The synthetic C++ tests exercise conversion, encoding, draining, duplicate frames and a simulated device failure. The session test drives two scripted schedules, decodes the finalized MP4s and checks each timestamp and image. The region test checks containment, negative monitor origins and local offsets. The pipeline test covers bounded storage, overflow, consumer handoff, concurrent shutdown, encoder failures and repeated sessions. Python tests use device mocks and run real exports when both FFmpeg and ffprobe are on PATH. The test suite uses Python 3.11 or later.

## Packaging

From the repository root in Developer PowerShell, with Inno Setup 6 installed in its default machine-wide location, run the following commands. Close the standalone app before rebuilding. PyInstaller replaces the output folder, so move any recovery files out of it first.

```powershell
python build.py
.\dist\recorder\recorder.exe
& "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" .\installer.iss
& ".\out\Screen recorder setup.exe"
```

The build copies the Release engine into `dist/recorder/ffmpeg/bin`, checks its bytes and exported functions, loads it with restricted dependency search and checks the packaged FFmpeg CLI for the required encoders. MSVC links the engine CRT statically. Distribute the whole folder. The installer uses a writable per-user application directory. The computer needs WebView2 and compatible display drivers. See [Windows release checks](WINDOWS_TESTING.md).

Development searches `native/build/Release`, then `native/build-msvc/Release`, then `ffmpeg/bin` for the DLL. Rebuild before launching `python main.py` after native changes. Use `python build.py --python-only` to omit the engine. Both builds require FFmpeg for export and audio preview.

## Recording and recovery

At startup the app attempts GPU NV12 with NVENC, then V2, then Python MJPEG. Each failed attempt is logged in `app.log`. Stop reports the pipeline, encoder, measured desktop capture FPS, dropped and duplicated frames. A failure during recording is surfaced without switching engines. The supplied Windows 1080p120 runs averaged 56.98 captured FPS and 119.21 encoded FPS with 52.52% duplicates. The requested rate controls output timing.

Preview opens the video in the Windows default player. With audio enabled the app first makes a temporary MP4 using the export settings. Microphone and Stereo Mix start independently. Mixing retains both inputs from the earliest sample through the latest, filling gaps with silence. If an input fails, the app reports the problem and keeps the remaining audio. If no samples arrive, the app warns before video-only export. The app buffers audio in memory until stop. Check memory use and synchronization during long recordings.

The native path replaces MSS, the non-contiguous three-channel NumPy view, OpenCV MJPEG compression and the subsequent MP4 transcode. The original 30-frame queue can retain about 237 MiB of BGRA data at 1080p. A 1080p60 full-frame read alone moves about 475 MiB/s.

### Audio timing

Python timestamps are monotonic `perf_counter()` seconds. The native engine uses `steady_clock` and measures elapsed microseconds from its first frame. At stop the app subtracts that duration from the Python stop request time, before encoder drain. The Python fallback uses the first queued frame timestamp. Neither path compares absolute native and Python clock readings.

PortAudio timestamps are local to each stream. Only the difference between callback and ADC time is used. Missing or implausible values fall back to callback arrival minus block duration. For tracks of at least 30 seconds the mixer estimates rate drift from the first and last callback windows and corrects deviations up to 0.5%. Larger deviations produce a warning. Sample loss or a driver stall cannot be reconstructed this way.

Search `app.log` for `AUDIO_CLOCK`, `VIDEO_CLOCK` and `AUDIO_SYNC` to compare raw timestamps, start and end times, durations, invalid timestamp counts, rate estimates and offsets. These timestamps are independent of wall-clock log dates.

### Pipeline v2

The caller selects the adapter that owns the output and prepares the first frame synchronously. The encoder worker opens FFmpeg before startup returns. Each active recording uses three engine workers in addition to the calling thread and any internal driver or FFmpeg threads.

```text
DXGI output → capture worker → raw queue (3 slots)
            → processing worker → NV12 queue (4 slots)
            → encoder worker → packet muxing → MP4
```

* Capture schedules against a monotonic epoch, acquires one output, crops with CopySubresourceRegion, submits the GPU copy and releases the desktop frame. Three staging textures rotate under exclusive leases. If all are busy, skip the deadline and try again on the next slot.
* Processing checks for GPU completion with a nonblocking Map. It releases the immediate-context mutex between retries and during conversion. It reads the mapped BGRA rows directly with swscale, optionally resizes and writes NV12. Unmap precedes lease return. Intel-to-NVIDIA capture still uses CPU readback and hardware upload.
* Both queues use fixed storage. An incoming image replaces the pending tail on overflow, preserving the first frame. A timing-only sample never displaces an image. Seven AVFrame holders are recycled. A refcounted FFmpeg buffer pool permits up to 64 NV12 allocations including frames retained by the asynchronous codec. Its limit is a failure guard, not a reservation.
* The encoder tries NVENC, AMF, QSV and libx264 in order. It fills skipped slots with the previous image, drains the codec and closes the MP4 after upstream queues close. PTS are consecutive integers in a 1/FPS time base. Muxing remains on this worker pending Windows evidence of I/O stalls.
* The ABI of recorder_start, recorder_stop, recorder_error and RecorderStats is unchanged. recorder_start selects v2 at native crop size. recorder_start_ex adds flags (1 for serial, 2 for GPU timing) and optional even output dimensions. After stop, recorder_report returns a UTF-8 profile on that thread until the next start or stop. The Python wrapper reads it when available.

* The C interface in `native/engine.h` supports one session. Serialize calls, supply a fresh UTF-8 output path and always call stop before unloading. An error string is valid until the next start or stop. Device loss or a display mode change ends capture. The writer attempts to finalize the partial file and reports the error at stop. Start a new recording to recreate the device.
* Native capture accepts even dimensions on one unrotated output, in physical desktop pixels, at 1–240 requested FPS. The selector maps the displayed screenshot to physical coordinates, including negative monitor origins, and limits each drag to its starting monitor. Odd dimensions are rounded down by one pixel on the right or bottom before pipeline selection. For example, 1309×743 becomes 1308×742 at the same origin. Hover over the selected-area icon to check the recording size. A spanning full desktop, unavailable DLL or failed native initialization uses Python MJPEG/AVI. A missing hardware overlay cursor may be absent from DXGI frames.
* Python continues to capture microphone and system audio independently. Export pads delayed audio starts using the first PortAudio sample time relative to video startup. Clock drift and input driver timing can still affect synchronization. H.264 is copied into MP4 with optional AAC. Python MJPEG is transcoded to H.264. WebM uses VP9/Opus and Ogg uses Theora/Vorbis. Failed processing leaves source files under `capture/` for recovery.

## Measuring capture

Run on a changing desktop with a refresh rate at least as high as the test rate. Use a fresh output name each time. The arguments are path, left, top, width, height, FPS and seconds. Use only rectangles that fit the display.

The benchmark prints every GPU and DXGI output, its rotation, attachment state and desktop bounds. Use the physical bounds for the arguments, including negative origins. For example, a monitor to the left of the primary display may start at −1920. A display at 150% scaling can report 1280×720 logical pixels for a physical 1920×1080 desktop. The DLL temporarily requests per-monitor DPI awareness on the calling thread and restores its previous context. On hybrid laptops, an Intel display and an NVIDIA encoder can work together via CPU readback. An encoder GPU with no attached outputs is normal.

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
| dropped | Missed slots, staging exhaustion and discarded updates |
| duplicated | Repeated frames submitted for static intervals or gaps |
| coalesced | Additional presentations combined by DXGI between acquisitions |
| elapsed_us | Wall time until stop or the failed capture attempt, excluding encoder drain |

Report capture/s, encoded/s including drain, the encoder, display refresh rate and all counters. For a successful run, use (encoded − duplicated) / elapsed seconds to estimate delivered updates per second. Static desktops naturally yield many duplicates. Check file duration and frame count separately. A nominal stream rate alone cannot validate throughput. Also test a static screen, region selection, switching display modes, repeated sessions, preview, export failure and a visible clap with audio.

### V3 conversion experiments

The Windows V2 measurements at 1080p60 recorded 18.16 and 27.59 ms per swscale call, with 359 and 703 staging-pool misses. That timer includes reading the mapped surface. A fast Map call alone cannot establish that subsequent CPU loads are fast.

| Mode | Input and ownership | Encoder |
| --- | --- | --- |
| `serial` | One BGRA staging texture, synchronous mapping and swscale on the capture thread | NV12, existing codec selection |
| `v2` | Three leased textures, asynchronous readback, swscale directly from mapped BGRA | NV12, existing codec selection |
| `cpu` | Copy active rows to one reusable aligned BGRA scratch frame. Unmap and return the lease before running the same swscale conversion from RAM | NV12, existing codec selection |
| `bgra` | Copy active BGRA rows into an FFmpeg reference-counted frame. No application-side NV12 conversion | NVENC packed BGRA or BGR0, H.264 4:2:0 |
| `gpu` | Capture-adapter D3D11 video processor converts full-range BGRA to studio-range BT.709 NV12. Read back Y and interleaved UV with the driver pitch | NVENC NV12 |

The app uses recorder_start_ex with REC_GPU_STRICT (32) to surface GPU startup failures and recorder_start for V2 compatibility. BGRA stays benchmark-only because Windows verification failed the range and matrix checks. In recorder_start_ex use one mode flag (0, 1, 4, 8 or 16 respectively for v2, serial, cpu, bgra or gpu) and optionally OR with 2 for GPU timing. Three worker threads, three staging slots, four processed queue entries and the encoder buffer ceiling remain unchanged for asynchronous modes. The GPU mode reuses a GPU input/output pair in immediate-context order. All experimental modes copy to CPU-owned buffers before unmapping. FFmpeg's mapped-memory copy routine is used for cache-line-aligned rows and pointers. Other layouts copy exactly the active bytes. At 1080p one packed frame is 7.91 MiB and NV12 is 2.97 MiB before padding. No shared cross-adapter surface is required.

Benchmark GPU and BGRA modes require native crop size and retain their CPU retry on runtime errors during startup. The report names the active pipeline. Errors after startup end the session to avoid mixing incompatible streams. NVENC's advertised pixel formats and successful initialization do not prove that the driver converts colors correctly.

### Windows comparison

From the repository root in Developer PowerShell, keep the same continuously changing SDR scene visible on the same display and power profile. Avoid covering it with the console. Check the DXGI output and encoder in each log. Run a static control separately.

```powershell
cmake -S native -B native/build-msvc -G "Visual Studio 17 2022" -A x64 -DRECORDER_TESTS=ON
cmake --build native/build-msvc --config Release --parallel
ctest --test-dir native/build-msvc -C Release --output-on-failure
ctest --test-dir native/build-msvc -C Release -R "^session_smoke$" --repeat until-fail:50 --output-on-failure
$bin = ".\native\build-msvc\Release"
& "$bin\color_smoke.exe" bars-bgra.mp4 bgra
& "$bin\color_smoke.exe" bars-gpu.mp4 gpu 0
python native/benchmark.py --runs 2 --seconds 30 --fps 60
```

The optional hardware color checks deliberately require the exact requested path. Use the Intel adapter index from the DXGI log in place of 0 if necessary. The tests decode black, white, red, green and blue bars and check the range, matrix, 8-bit 4:2:0 output, frame count, timestamps and duration. The CPU path retains swscale's default BT.601 coefficients and signals SMPTE 170M. The experimental hardware modes target limited BT.709. Exclude a mode if its color check fails. The GPU color test uses a synthetic texture and a blocking read for verification. The live benchmark tests asynchronous readback.

```powershell
# Matched test of the cost of reading mapped BGRA
python native/benchmark.py --runs 2 --seconds 30 --fps 60 --modes v2 cpu
# Full comparison at 1080p30, 60 and 120
python native/benchmark.py --runs 2 --seconds 30
# One run without Python
& "$bin\bench.exe" gpu60.mp4 0 0 1920 1080 60 30 gpu
```

The runner reverses mode order on even runs. It creates a new bench-* directory beside bench.exe with MP4s, logs and summary.csv. Add `--qhd` only if a 2560×1440 rectangle fits. Use `--left` and `--top` for another desktop origin. A failed launch leaves a log and the remaining runs continue. Filter out rows with fallback=True. The serial control shares the current scheduling fixes and encoder buffer pool.

For matching V2 and CPU runs, readback.csv compares per-image means for the same encoder, dimensions and requested FPS. A positive mapped_minus_aligned_ms suggests reading mapped memory contributes to conversion cost. A positive mapped_minus_copy_and_aligned_ms means the difference also covers the copy. These are separate runs with potential workload, clock and cache variation. Confirm the result across repeats using staging lifetime and delivered updates.

### Reading the profile

Compare **capture_fps** and **delivered_updates_s** first. The latter counts encoded packets minus deliberate repeats per capture second. Encoded FPS includes repeats and uses wall time through drain. Desktop presentations are not necessarily visually distinct within a crop.

| Signal | Interpretation |
| --- | --- |
| capture_timeouts, pointer_only, no_update_slots | No desktop image for that poll, including pointer events. Timeouts can also occur during startup. This alone cannot establish overload. |
| missed_slots, staging_full | Late scheduler deadlines or exhausted GPU staging pool. Both contribute to dropped. |
| raw_full, processed_full, queue_overflows | Queue saturation, including suppressed timing samples. Only replaced images contribute to discarded_raw and discarded_processed. |
| coalesced | DXGI combined presentations. This can happen normally when display refresh exceeds requested FPS. |
| nv12_buffers | Actual underlying pool allocations during this session. |
| map_retries, readback_until_mapped | GPU not ready and elapsed copy-to-map latency including raw queue time. |
| highest_measured_worker_time | Largest accumulated service time, a diagnostic lead. Inspect the stage timings and queue depths indirectly via latency and overflow counts before attributing a bottleneck. |

Each row shows count, mean, approximate p95 (upper histogram bucket edge), max and total in milliseconds. Fixed histograms use 16 subdivisions per power of two. Timers overlap. Never add child stages to parent service times. Capture and processing service rows exclude first-frame setup. Encoder calls include drain and receive polls returning EAGAIN/EOF. Consumer wait measures idle time, queue latency measures time from push to pop.

Compare p95 with the frame budget (16.67 ms at 60 FPS, 8.33 ms at 120 FPS). High raw queue latency with staging pressure points to readback or conversion. High processed latency with discarded updates points downstream. Check encoder_submit, packet_receive and mux_write separately. GPU timestamps are optional benchmark queries. Invalid or unavailable samples are omitted. copy_submit measures CPU submission including Flush in v2. Map counts individual attempts. For serial and V2, swscale reads mapped pixels directly. In the experimental modes cpu_memcpy measures copying the full active image, including both planes for NV12. Driver-internal copies are outside this metric.

* image_processing includes Map retries, active copies, conversion and Unmap for real images. processing_service also includes timing-only samples. Compare image_processing p95, delivered_updates_s and duplicate_percent against the budget. A low processing time alone cannot establish throughput.
* staging_lifetime covers acquisition, queue residence and readback through lease release for processed images. mapped_lifetime runs from successful Map through Unmap. Raw and processed queue mean/peak depths are sampled at enqueue attempts, including full queues.
* video_processor_submit measures CPU submission. gpu_copy_and_vp times the combined GPU crop, conversion and staging copy when timestamps are valid. Do not treat it as isolated video-processor time.
* cpu_percent is process CPU time normalized across logical processors. peak_working_set_mib and peak_commit_mib are process lifetime peaks. Once per second the control thread samples Windows PDH GPU Engine counters for the benchmark PID. The reported percentages average the busiest engine per sample overall and for VideoEncode and VideoProcessing. A driver may use other engine categories. These are process metrics across adapters, not whole-device utilization. A value of -1 indicates unavailable data. Check gpu_samples before interpreting the result.

## License

MIT License
