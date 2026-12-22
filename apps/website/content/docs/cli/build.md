---
title: 'soundor build'
description: 'Builds the plugin for release: one production UI bundle, then every runtime, or one.'
---

```sh
soundor build [runtime] [--config <path>] [--out <dir>]
soundor build --target standalone [--debug] [--config <path>] [--out <dir>]
soundor build <runtime> --debug [--config <path>] [--out <dir>]
```

`build` makes what you ship: it generates the contract for production,
bundles the UI once (minified, tree-shaken), then runs each runtime's build
with it.

| Argument / option     | What it does                                                                      |
| --------------------- | --------------------------------------------------------------------------------- |
| `runtime`             | Only this runtime: `soundor build web`. All of them without.                      |
| `--config <path>`     | The config to use, instead of finding `soundor.config.ts`.                        |
| `--out <dir>`         | Output directory, relative to the current directory. Specify a runtime or target. |
| `--target standalone` | Native live player. On Windows, `--debug` builds a file player.                   |
| `--debug`             | A [debug build](#debug-builds), for tests. Needs a runtime with DevTools.         |

## What each runtime makes

- **VST3:** a Release VST3 bundle, for the machine's platform, with the UI
  compiled to Hermes bytecode and no DevTools bridge, in `.soundor/dist/vst3/`.
  It links the prebuilt engine of the runtime's engine version
  ([Soundor Engine](/docs/engine)). On macOS it signs as its last step
  ([signing](/docs/vst3-runtime#signing-and-distributing-on-macos)).
- **Web:** a static site in `.soundor/dist/web/`, with relative URLs, so it
  works from any path and in an iframe ([web runtime](/docs/web-runtime)).

## Standalone player

Run `soundor build --target standalone` in a project with `vst3Runtime()`.
Build on the target OS with CMake 3.25 or newer, Ninja and a C++20 compiler.
The player supports effects with one mono or stereo main bus in each
direction. Build trusted projects only. Packaging runs the plugin.

| Platform    | Audio     | Additional requirements                                          |
| ----------- | --------- | ---------------------------------------------------------------- |
| Windows x64 | ASIO      | Visual Studio C++ tools and an ASIO driver                       |
| macOS       | CoreAudio | Xcode command line tools and microphone access for live input    |
| Linux x64   | ALSA      | ALSA and X11 development headers, X11 or XWayland for the editor |

The CLI builds the release VST3 in the project cache. Each build packages
that bundle with the player and notices in a fresh directory under
`.soundor/dist/standalone/` or `--out`. A regular `soundor build` still
builds the configured runtimes without packaging the player.

Extract the whole ZIP. On macOS open the app. On Linux run the executable
beside the `plugins` directory. Choose one interface with at least one
input and two outputs, a mono input or stereo pair and an output pair.
Lower your monitor level before selecting **Start audio**. Use **Apply**
after changing settings. **Stop** releases the device and **Refresh**
rescans the device list. Reopen the panel with the settings button below
the editor. macOS uses the device's default sample rate.

On macOS, click a field to expand its choices inside the panel. Click a
value to select it and close the list. Scroll within long lists to see
more devices or channels.

On Linux, choose a duplex ALSA device. Set **Sample rate** to a rate supported
by both input and output or leave it on **Auto** (44.1 kHz preferred, then
48 kHz). Switching devices resets the selector to **Auto**. Start with
128 frames and three **ALSA periods**. Click **Apply** and check the actual
period and buffer sizes in the panel. These are frame counts, not measured
round-trip latency. Try four periods if you hear dropouts. The player saves
working settings after processing starts.

A single input feeds both sides of a stereo effect. With a pair, the
player requests stereo input and averages left and right if the effect
only accepts mono. A mono output plays on both sides. Routing is saved
after successful processing. Plugin state is saved on normal close.

On Windows choose **Apply** in **Audio Settings**. Press Alt+Space to
reopen the dialog. The ASIO player recalls device settings by application
name and plugin state and editor scaling by VST3 class ID.

The [standalone options](/docs/cli/config#standalone-player) control the
file name, icon, toolbar and first buffer size. Use these builds for local
testing. macOS apps are ad-hoc signed and not notarized. Before distribution,
review signing, dependency terms, notices and source obligations.

### Debug file player

On Windows x64, build a local practice and testing app with the VST3 runtime
and the same build tools as the ASIO player.

```sh
soundor build --target standalone --debug
```

The app folder and ZIP appear under `.soundor/debug/standalone/` or
`--out`. The player uses the configured icon and adds ` Debug` to the
app name. It includes the debug plugin with DevTools. **Never ship it.**

Open the app, choose **Open audio file…** in the **Audio** panel, select
a WAV, MP3 or FLAC clip, then press **Play**. The clip loops through your
plugin and plays on the default Windows output. Volume starts at 25%.
**Pause** holds your place. **Stop** rewinds to the beginning.

Use short clips. Each decoded or converted audio buffer is limited to
64 MiB. The player opens no microphone or ASIO driver and leaves live
settings and sessions untouched. Toolbar and ASIO buffer options apply
only to the live player.

## Debug builds

`soundor build vst3 --debug` makes a Debug plugin with DevTools for
[end-to-end tests](/docs/testing/e2e) and the [Driver](/docs/driver/vst3), then
exits. **Never ship it.** Its output is apart from releases, in
`.soundor/debug/vst3/`, or in `--out`:

```sh
soundor build vst3 --debug --out e2e/build
# e2e/build/My Plugin.vst3
```

Its UI is embedded, so the bundle stands alone. It has build folders of its own,
so it can run during a [`soundor dev`](/docs/cli/dev) without disturbing it. It
is incremental: with nothing changed, it does little.

`--out` replaces what the build makes there and leaves everything else, so a
plugin you have since renamed stays until you delete it.

## Good to know

- **A runtime that fails** does not stop the others: `build` builds each one,
  then reports every failure, and exits with an error if any failed.
- **One bundle for all:** every runtime gets the same production UI, so a
  plugin behaves the same in each.
- **In CI,** run [`soundor doctor`](/docs/cli/doctor) first: it says what is
  missing before a long native build fails on it.
