---
'@soundor/vst3-host': minor
---

Add opt-in Windows x64 ASIO live-play mode (`SOUNDOR_VST3_HOST_ASIO=ON`, default `OFF`) using pinned PortAudio and Steinberg ASIO SDK 2.3.5, with restartable stream recovery, stereo output pair routing, persisted settings (`--asio-settings` and `Play-Centish.ps1`), a native Win32 Audio Settings dialog (`Alt+Space`), and automatic per-plugin session recall across launches. Prepare live VST3 buffers and parameter queues before playback and defer editor changes when the queue is busy. Add an optional ASIO toolbar with input and output meters, mute, monitor volume, stream status, driver latency and access to Audio Settings. The Size menu scales resizable plugin editors and remembers each plugin’s selection across launches in settings mode. Use `--no-toolbar` for a bare editor.
