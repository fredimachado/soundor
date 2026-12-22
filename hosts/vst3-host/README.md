# @soundor/vst3-host

A standalone VST3 host for tests and development: a native executable driven
from Node.js. It loads a `.vst3` bundle by path, processes audio offline
(parameters, MIDI, transport, state), and opens the plugin's editor in a
native window when asked. Any VST3 plugin, made with Soundor or not.

```sh
pnpm add -D @soundor/vst3-host
```

```ts
import { launchHost } from '@soundor/vst3-host';

const host = await launchHost({
  plugin: 'build/MyPlugin.vst3',
  sampleRate: 48_000,
  blockSize: 512,
});
try {
  const [first] = await host.getParameters();
  await host.setParameter(first!.id, 0.5);
  const input = new Float32Array(48_000);
  const { outputs } = await host.process({ inputs: [[input, input]] });
} finally {
  await host.close();
}
```

The executable comes in a platform package installed with this one, at the
same version: Linux x64 (glibc), macOS (arm64 and x64) and Windows x64.
Installing compiles and downloads nothing else.

For live auditioning, select a WAV, MP3, or FLAC file in the host or call
`host.setAudio({ file })` with its path. The file loops through the plugin
while live audio is running and the transport is playing.

## CoreAudio and ALSA live players

The Linux player uses libasound directly. Choose the card name followed by
`hw:CARD=…,DEV=…` for direct hardware access. Busy interfaces stay visible.
Close applications holding the interface and refresh the list. Software PCMs such as `default` may add buffering.
If an earlier build saved a different device name, select the device again.
**Sample rate** lists rates supported by both input and output. **Auto** prefers
48 kHz, then 44.1 kHz. Choose a rate and click **Apply** to run at that rate.
The player recalls the choice after successful playback. Switching devices
resets the selector to **Auto**.
It supports interleaved float and signed 16-, 24- and 32-bit PCM.

Start at 128 frames and three periods. The panel displays negotiated
period size, capture and playback buffer capacities in frames, whether ALSA
linked the streams and whether the audio thread obtained real-time priority.
The worker first requests real-time scheduling directly, then tries the
desktop real-time service through SDL if the direct request fails. Without
either grant it continues at normal priority. The panel shows the priority
reported by Linux at startup.

The VST3 processes one negotiated period at a time. On a buffer error the
worker stops both streams, primes playback with silence and restarts the pair.
If linked startup fails it tries starting capture first, then starts playback
with the first processed block queued. Persistent errors identify the failing
operation and report separate error counts.

Playback priming shows how many frames are queued at playback start. After
a playback underrun during a running stream, the player fills the remaining
playback capacity on restart. At 128 frames and three periods, this changes
the target from 256 to 384 frames, adding about 2.7 ms at 48 kHz. Apply or
restart to try the shorter queue again.

On Linux use **Test I/O** to restart the selected device with the same settings
and send silence to every output without processing the effect. This test
does not save routing. Use **Stop** to end it or **Start audio** to play.
Compare buffer errors over the same interval in each mode. Peak render shows
the longest render (including PCM conversion) alongside one period in ms.
Over budget counts renders longer than a period. Peak I/O reports the longest
capture and playback transfers including waits, excluding the first block
after each start. Peaks include time the OS ran other tasks.

The panel counts input and output buffer errors separately.
Audio load estimates the fraction of real time used for processing. Skipped
blocks count callbacks silenced while the plug-in was busy. Restarting the
stream resets the counters.

On macOS or Linux, run `soundor build --target standalone` from a Soundor
project. From this directory you can also package an existing trusted
single-effect bundle with CMake 3.25+, Ninja and a C++20 compiler.

```sh
cmake -P cmake/Standalone.cmake "/path/to/My Effect.vst3"
```

On macOS you can pass a second argument with a path to an `.icns` file.
The ad-hoc signed test app contains the VST3 under `Contents/PlugIns`.
On Linux install ALSA and X11 development headers. Run the extracted
executable beside its `plugins` directory with X11 or XWayland. Both
packages contain notices and are written under `build/native-player/packages`.

Select a duplex device, input channel or pair, stereo output pair and
buffer size. Start at a low listening level. **Start audio** opens the
stream. On macOS the device supplies the default rate. Grant microphone permission
for capture. **Apply** restarts the stream. **Stop** releases it and
**Refresh** rescans. The player saves routing after processing and saves
the VST3 session on normal close, both by class ID.

`--check` tests the bundled effect's mono and stereo routing offline.
`--check-editor` opens and closes the editor without starting audio or
loading user settings. To build the native tests use
`-DSOUNDOR_NATIVE_PLAYER=ON -DSOUNDOR_VST3_HOST_BUILD_TESTS=ON`.
The Linux ALSA test uses an isolated, clocked stereo device. Real devices are still
needed to confirm latency, channel routing and permission prompts.

## Windows debug file player

Run `soundor build --target standalone --debug` in a project with the VST3
runtime. The app and ZIP go under `.soundor/debug/standalone`. The package
includes a debug VST3 with DevTools for local testing only.

The editor opens with the development host controls visible and playback
stopped. In **Audio**, choose **Open audio file…**, select a short WAV, MP3
or FLAC clip and press **Play**. Audio loops through the plugin on the
default Windows output. **Pause** keeps the playhead in place and **Stop**
rewinds. This mode uses neither ASIO nor microphone input and leaves the
live player's settings alone.

To test packaging, set `SOUNDOR_TEST_DEBUG_STANDALONE_VST3` to a trusted
debug VST3 bundle and run `pnpm exec vitest run --config vitest.native.config.ts tests/native/standalone.test.ts`
in this directory. The test extracts the ZIP and checks the plugin offline.

## Windows ASIO live play (opt-in)

An opt-in, JUCE-free Windows x64 build (`SOUNDOR_VST3_HOST_ASIO=ON`, default
`OFF`) runs a VST3 effect with mono or stereo main buses against one Windows ASIO
driver with its native editor window, bypassing SDL audio and the Node
protocol.

### Build and test

From `hosts/vst3-host` (using the workspace MSVC wrapper when `cmake` is not
on `PATH`):

```powershell
node ../../native-toolchain/src/cli.ts run cmake -S . -B build/asio -G Ninja -DCMAKE_BUILD_TYPE=Release -DSOUNDOR_VST3_HOST_ASIO=ON -DSOUNDOR_VST3_HOST_BUILD_TESTS=ON
node ../../native-toolchain/src/cli.ts run cmake --build build/asio
node ../../native-toolchain/src/cli.ts run ctest --test-dir build/asio --output-on-failure
```

Default builds (`SOUNDOR_VST3_HOST_ASIO=OFF`) never fetch or link PortAudio or
the ASIO SDK; hardware-free unit tests (`soundor_vst3_host_asio_test`) still
build and run with ASIO off.

ASIO builds also run `soundor_vst3_host_live_test`. This test loads Fixture
Gain without an audio device. It checks all four mono/stereo bus layouts with one or two hardware inputs,
short blocks, silent sidechain input,
editor changes and ordinary C++ heap operations on the host processing thread.
It cannot detect allocations inside a plugin DLL, the driver or other allocators.

### Package a portable Windows app

In a Soundor project with a mono or stereo release effect, run
`soundor build --target standalone` to build and package the project directly.
This target uses the VST3 runtime, stores intermediates in the project cache
and writes a fresh folder and ZIP under `.soundor/dist/standalone`.
The optional `standalone` configuration controls the application file name,
icon, toolbar and first-run ASIO buffer size.

From `hosts/vst3-host` in a Soundor checkout with the native build prerequisites
above, pass a trusted release VST3 bundle and an optional Windows icon.

```powershell
pnpm standalone "D:\plugins\My Effect.vst3" "D:\art\My Effect.ico"
```

The command builds a Windows x64 GUI player, embeds the icon, and stages the
player, the bundle with its resources, and dependency notices in a fresh
directory under `build/standalone/packages`. It loads the staged plugin offline
and checks that the main input and output each have one or two channels before writing the ZIP. This executes plugin
code. Packaging does not rebuild the plugin or install a driver.

Extract the whole ZIP and double-click `My Effect.exe`. The player finds
`My Effect.vst3` beside itself, independent of the working directory. No Node.js
or developer tools are needed to launch it. Install the interface's ASIO driver.
The player reads `%LOCALAPPDATA%\Soundor\<app name>\asio-v1.json` and opens
Audio Settings if it needs a selection. Session recall and editor scaling
use the plugin class ID. Moving the folder preserves these preferences.

- `--no-toolbar` hides the host strip. Audio Settings remains in the window's
  system menu and is available to compatible plugin UIs.
- `--check` checks loading without showing the editor or starting audio.
  Exit code zero means both main buses are active and supported.

To test packaging with a trusted single-effect fixture, set
`SOUNDOR_TEST_STANDALONE_VST3` to its absolute bundle path and run
`pnpm exec vitest run --config vitest.native.config.ts tests/native/standalone.test.ts`
from this package. The test extracts a renamed player and checks loading without
opening audio hardware.

The ZIP is an unsigned local test build. Before publication, test on a clean
Windows machine, check the plugin's dependencies and notices, and address the
[ASIO licensing requirements](#dependencies-and-licensing).

### One-command play

Close other audio hosts first, then run from `hosts/vst3-host`:

```powershell
.\Play-Asio.ps1 -Plugin 'D:\plugins\Effect.vst3'
```

`Play-Asio.ps1` launches `--asio-settings`, restoring the last confirmed
settings from `%LOCALAPPDATA%\Soundor\<bundle name>\asio-v1.json`.
On first use, choose a driver in Audio Settings. The initial selection uses
input 1, outputs 1–2 and 128 frames. Explicit flags (`-Driver`, `-InputChannel` /
`-Channel`, `-Frames`) override only the fields you pass. An explicit input
channel selects mono. Older settings files keep their single input.

List installed ASIO drivers or override individual fields (`-Plugin`,
`-Driver`, `-InputChannel`, `-Frames`, `-HostExe`):

```powershell
.\Play-Asio.ps1 -List
.\Play-Asio.ps1 -Plugin 'D:\plugins\Effect.vst3' -Frames 64
.\Play-Asio.ps1 -Plugin 'D:\plugins\Effect.vst3' -Driver 'Example ASIO' -InputChannel 2 -Frames 64
```

Direct CLI invocations:

```powershell
.\build\asio\bin\soundor-vst3-host.exe --asio-list
.\build\asio\bin\soundor-vst3-host.exe --asio-settings 'D:\plugins\Effect.vst3' [--driver 'Example ASIO'] [--input 2] [--frames 128] [--no-toolbar]
.\build\asio\bin\soundor-vst3-host.exe --asio 'D:\plugins\Effect.vst3' 'Example ASIO' 2 128 [--no-toolbar]
```

### Input and output routing

In **Audio Settings**, select a mono input (for example **Mono 2**) or an
adjacent stereo pair (**Stereo 1-2**, **Stereo 3-4**, and so on). The
**Live Stream Status** panel shows the plugin's active channel counts.
The player saves the confirmed input selection with the driver settings.

- A single hardware input uses the effect's default layout. The player
  copies it into both inputs of a stereo effect.
- A stereo pair feeds left and right separately. If the effect defaults to
  mono input, the player tries stereo input with its default output first,
  then with the other output width. For a mono-only input the player sends
  the average of the two channels.
- The hardware output is always a stereo pair. A mono plugin output plays
  on both sides. Auxiliary inputs stay silent.

### Standalone toolbar

The Windows ASIO editor shows a toolbar by default. Add `--no-toolbar` to
either playback command or use `-NoToolbar` with the launcher for a bare
editor. The choice applies to that launch only. Audio Settings remains
available from the window menu in both modes.

- **Playing** shows the actual driver buffer size in frames and the sum of
  reported input and output latency in milliseconds. `N/A` means a driver
  value is missing. Plugin latency is separate in **Audio Settings**.
- **IN** shows the highest peak across the selected inputs. **OUT** shows the higher of the two
  outputs after monitor gain. Each segment represents 3 dB. The red indicator
  holds for about one second after a peak reaches full scale.
- **Size** scales the editor and toolbar together from 75% to 300% for
  resizable plugins. The host disables sizes outside the plugin limits or
  current display's work area. With `--asio-settings`, the host saves your
  selection immediately in a separate `<VST3 class ID>.zoom` file beside the
  plugin session. If the saved size is too large on another display, the
  host uses a smaller available size without replacing your preference.
  Manual window drags leave it unchanged. Bare editors and positional
  `--asio` launches bypass size recall.
- **Volume** starts at 55% and ranges from silence to unity gain. **Mute**
  silences the output while processing and input metering continue. Unmuting
  ramps back to the selected level. These host controls survive audio settings
  changes and reset on relaunch. They leave plugin parameters and presets alone.

### Audio settings and recovery

- **In-editor Audio Settings**: press `Alt+Space` and choose **Audio
  Settings...** from the editor window's system menu without stopping live
  audio. Choose an exact ASIO driver, a mono input or stereo pair, stereo hardware
  output pair (`1-2`, `3-4`, ...), and requested buffer frames, and inspect the
  live sample rate, actual driver buffer size, reported input/output/total
  latencies (explicitly shown as `Unavailable` when missing), and plugin
  latency separately.
- **Retained plugin edits and persistence**: **Apply** reconfigures the same
  loaded plugin instance (retaining edits) and atomically writes
  `%LOCALAPPDATA%\Soundor\<bundle name>\asio-v1.json` only after a processed audio
  block is confirmed. **Cancel** discards draft changes and keeps audio
  playing. Positional `--asio` launches and `--asio-list` bypass persistence.
- **Vendor ASIO Control Panel**: opens `ASIOControlPanel()` on the currently
  playing driver only (refused for inactive or different draft drivers). Rate,
  buffer, or reset notifications reconcile cleanly on return.
- **Recovery without silent substitution**: if a saved file is invalid, hardware
  is missing, a switch fails, or playback stalls, the host rolls back once to
  the previous working selection (when switching) or opens recovery settings
  with **Retry** and **Cancel** instead of switching drivers or falling back to
  WASAPI.

### Automatic plugin session recall

Launch a compatible plugin with `--asio-settings <bundle>`. After the first
confirmed audio block, a normal close saves the plugin's VST3 component and
controller state. The host restores it once on the next launch, before the
editor opens or audio starts. Changing the buffer size or driver keeps the
current edits in memory. State is saved only on close, so a crash loses
edits made since the last successful save.

Each VST3 class has one session at
`%LOCALAPPDATA%\Soundor\vst3-host\sessions\<class-id>.v1`. Moving or updating
a bundle with the same class ID reuses the session. The plugin decides which
settings its state includes. ASIO routing is stored separately. The positional
`--asio` mode and the regular host protocol do not read or write these sessions.

To start fresh, close the host and move the class's file out of the sessions
folder. A damaged or incompatible session starts with plugin defaults. Before
replacing it, the host keeps the original with a `.rejected` suffix. If that
backup already exists or cannot be created, the original stays in place.
Unreadable files and states larger than 16 MiB are left alone. Check the
terminal for restore or save warnings.

### Dependencies and licensing

When `SOUNDOR_VST3_HOST_ASIO=ON`, CMake downloads pinned upstream archives into
the local Soundor cache (`%LOCALAPPDATA%\Soundor\cache\vst3-host\downloads`,
SHA-256 verified, never committed to Git):

- **PortAudio** (`628552cae0e9fefc3d035cc86ad93fa7574928cf`, MIT) — built as a
  static library with ASIO as the only host API (WASAPI, DirectSound, WMME, and
  WDM-KS are disabled), with private configure-time adaptations for ASIO SDK
  2.3.5 (`ASIOInt32`), non-mutating sample-rate checks, checked buffer disposal,
  callback completion timeouts, latency validity, actual driver buffer frames,
  and lock-free invalidation tracking.
- **Steinberg ASIO SDK 2.3.5** (`2026-12-10`, dual-licensed under GPLv3 or the
  Proprietary Steinberg ASIO License) — local development and testing need no
  prior agreement; external distribution must follow either GPLv3 or a signed
  Steinberg ASIO SDK License Agreement.

### Known shortcomings

- **Windows x64 opt-in only**; no named preset library, dry mix, hot-plug guarantees,
  or measured round-trip latency calibration.
- **Non-mutating rate handling**: reads the driver's current sample rate via
  `ASIOGetSampleRate()` and refuses to switch drivers, fall back to WASAPI, or
  silently change sample rate; only the vendor's ASIO Control Panel changes
  hardware sample rate.
- **Real-time limits**: the ASIO host prepares VST3 buffers and parameter
  queues before playback. It defers edits when the editor holds the queue
  lock and mutes a block when plugin reconfiguration holds the processing
  lock. Plugins, drivers, large edit bursts and OS scheduling can still
  cause glitches. On stop the host reports callback sizes, driver overruns
  and underruns, and host skips and errors separately.
- **Software renderer fallback**: sets process-local `SOUNDOR_RENDERER=cpu`
  only if unset.
- **Stalled playback watchdog**: enters recovery if no processed audio block
  arrives within 5 seconds after stream start or during playback.
- **Uncertain teardown preservation**: if an ASIO driver fails to stop, abort,
  or dispose buffers cleanly, the host enters a terminal preserved state and
  exits without freeing callback-owned resources.

Documentation: [user guide](https://soundor.dev/docs/testing/vst3-host) and
[internals](https://soundor.dev/docs/contribute/vst3-host) (building from
source, prebuilt selection, releases).

## License

MIT (LICENSE). See [NOTICE.md](NOTICE.md) for the VST3 SDK, SDL, miniaudio,
Dear ImGui, and Inter. VST and ASIO are registered trademarks of Steinberg
Media Technologies GmbH.
