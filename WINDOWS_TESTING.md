# Windows release checks

Use a Windows 10 or 11 x64 machine. Follow the README build and test commands on the release revision. Record the revision, Windows version, GPU, drivers, monitor refresh rate, DPI, audio devices and FFmpeg version. Save app.log and sample files outside dist before rebuilding. Mark each case with its result and attach errors.

## Recording

- [ ] Run CTest and the Python suite with FFmpeg and ffprobe on PATH. Verify GPU and CPU color bars separately. Track BGRA as an experimental known failure.
- [ ] Launch python main.py. On a changing desktop, record full screen for 30 seconds each at 30, 60 and 120 requested FPS. Check dimensions, motion, duration, start, manual stop and timed stop.
- [ ] Repeat each rate with an even selected rectangle. Verify the four crop edges, scaling, negative monitor origins where available and selector cancellation. Verify an odd selection remains eligible for native recording. Check Python compatibility separately with a spanning full desktop. Reject empty regions.
- [ ] At 100%, 125% and 150% scaling, test odd width, odd height and both odd on primary and secondary displays. Include a display to the left of the primary, a reverse drag and drags across the right and bottom edges. Confirm selection stays on the starting monitor. Escape should preserve the last selection.
- [ ] For 1309×743 at (29, 198), verify the selected icon tooltip and log show 1308×742 at the same origin. On a working NVENC machine, check for gpu_nv12 and no odd-size fallback. Check preview edges and export to crop.mp4 in the repository root.

```powershell
Select-String -Path .\app.log -Pattern '\(REGION\)|pipeline=|Initialization failed' | Select-Object -Last 10
.\ffmpeg\bin\ffprobe.exe -v error -select_streams v:0 -show_entries stream=width,height -of csv=p=0 .\crop.mp4
```

- [ ] Inspect each log for the selected pipeline, encoder, capture FPS, dropped and duplicated counts. Compare capture rate to encoded rate. Duplicate frames do not count as new desktop updates.
- [ ] Test GPU NV12 on compatible hardware. Test V2 on a system without NVENC. Run the Python-only build. Check startup warnings explain each fallback. No automatic selection should use BGRA.
- [ ] Trigger display loss during capture, then stop. Check the error, partial file recovery and absence of an engine change. Repeat with a missing audio device and an unwritable export destination. Verify the next recording succeeds.

## Sound, preview and export

- [ ] Test silence with both inputs disabled, mic only, Stereo Mix only and both together. Confirm both voices and system sounds are present when selected.
- [ ] Play simultaneous flash and click markers at the beginning, middle and end of a 15-second clip and a 30-minute or longer clip. Use speakers for mic pickup. Compare the flash frame timestamp and audio waveform onset in an editor. Record offsets in ms for each input and the change from first to last. Investigate visible lag, growing drift, gaps or truncation before release. Monitor memory and disk usage.
- [ ] Preview twice from the save screen. Check playback, seeking and sync, then close the player and save. Repeat with a silent capture.
- [ ] Export separate clips to MP4, WebM and Ogg with and without audio. Check playback, duration, sync and seeking. Check H.264/AAC, VP9/Opus and Theora/Vorbis respectively. The export log should show vcodec=copy for native MP4 and libx264 for Python MP4.

```powershell
.\ffmpeg\bin\ffprobe.exe -v error -show_streams -show_format .\sample.mp4
```

## Lifecycle and distribution

- [ ] Run ten consecutive record, stop and save cycles, alternating audio inputs and rates. Check for stale frames or sound, stuck controls, growing handles and orphan processes.
- [ ] Close the app idle, during recording and after a failed export. Verify shutdown completes, devices reopen and failed exports retain their sources.
- [ ] Build with python build.py. Compare the two SHA256 values below. On a clean user account without development tools or FFmpeg on PATH, run the complete standalone folder and repeat capture, preview and all exports.
- [ ] Compile installer.iss, install as a standard user and launch from the shortcut. Repeat the standalone checks, inspect app.log, restart and uninstall. Confirm saved exports survive uninstall.

```powershell
Get-FileHash .\native\build\Release\recorder_engine.dll, .\dist\recorder\ffmpeg\bin\recorder_engine.dll
```

## Windows audio regression

From Developer PowerShell in the repository root, with the shared FFmpeg SDK in place, run the following commands.

```powershell
python -m pip install -r requirements.txt
$env:PATH = "$PWD\ffmpeg\bin;$env:PATH"
python -m sounddevice
python -m unittest discover -s tests -p test_audio.py -v
python -m unittest discover -s tests -v
cmake -S native -B native/build -G "Visual Studio 17 2022" -A x64
cmake --build native/build --config Release
python main.py
```

In a second PowerShell window at the same path, use this test source for simultaneous 100 ms flashes and tones every five seconds. Start at low speaker volume. Close the player with Q.

```powershell
.\ffmpeg\bin\ffplay.exe -f lavfi "color=black:s=640x360:r=60,drawbox=color=white:t=fill:enable='lt(mod(t,5),0.1)'[out0];aevalsrc='0.1*sin(2*PI*880*t)*lt(mod(t,5),0.1)':s=44100[out1]"
```

- [ ] With Stereo Mix enabled on the playback device, run the 4K 60 FPS case with each input separately and both inputs together. Include a short immediate stop and a 30-minute session. Speak during each microphone test. Review both preview and exported media.
- [ ] Disable one requested input and repeat with both selected. Check the warning identifies the unavailable input, the other remains audible, and save still works. Restore the input and repeat. If all devices fail to initialize, verify the error is visible and the recorder can restart.
- [ ] Compare the offsets at the beginning and end. A driver reporting invalid ADC timestamps should produce an AUDIO_CLOCK warning and bounded offsets. Check that the selected pipeline and encoder remain unchanged during each session.

Save the MP4 as audio-check.mp4 in the repository root for these checks.

```powershell
Select-String -Path .\app.log -Pattern 'AUDIO_CLOCK|VIDEO_CLOCK|AUDIO_SYNC|\(AUDIO\)|\(NATIVE\)' | Select-Object -Last 35
.\ffmpeg\bin\ffprobe.exe -v error -show_entries stream=codec_name,start_time,duration,sample_rate,channels -of json .\audio-check.mp4
```
