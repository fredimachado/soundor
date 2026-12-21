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
| `--target standalone` | Windows ASIO player, or a file player with `--debug`.                             |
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

On Windows x64, run `soundor build --target standalone` in a project with
`vst3Runtime()`. This opt-in target requires Visual Studio C++ tools, CMake
3.25 or later, Ninja, and an effect whose main input and output each default
to mono or stereo. Any combination of these two widths works.
It builds the player from source and downloads pinned dependencies on first
use. The plugin runs during the offline packaging check. Build trusted
projects only.

The CLI runs the VST3 release build in the project cache and packages that
exact bundle with the player and notices. The app folder and ZIP appear in
a new directory under `.soundor/dist/standalone/` or `--out`. Existing VST3
releases stay in place. A regular `soundor build` still builds the configured
runtimes without packaging the player.

Extract the entire ZIP, install your interface's ASIO driver and open the
executable. On first use, choose a driver, a mono input or stereo pair and
a stereo output pair. A single input feeds both sides of a stereo effect.
With a pair, the player requests stereo input and averages left and right
if the effect only accepts mono. Mono output plays on both speakers.

Press Alt+Space and
choose **Audio Settings** to change them later. The player recalls device
settings by application name and plugin state and editor scaling by VST3
class ID. The [standalone options](/docs/cli/config#standalone-player)
control the file name, icon, toolbar and initial buffer size.

These unsigned builds are for local testing. Before distribution, review
the plugin and ASIO SDK terms, required notices and source obligations.
Packaging does not sign the app or grant redistribution rights.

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
