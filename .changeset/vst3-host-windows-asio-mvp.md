---
'@soundor/vst3-host': minor
---

Add opt-in Windows x64 ASIO live-play mode (`SOUNDOR_VST3_HOST_ASIO=ON`, default `OFF`) using pinned PortAudio and Steinberg ASIO SDK 2.3.5, with restartable stream recovery, stereo output pair routing, persisted settings (`--asio-settings` and `Play-Centish.ps1`), a native Win32 Audio Settings dialog (`Alt+Space`), and automatic per-plugin session recall across launches.
