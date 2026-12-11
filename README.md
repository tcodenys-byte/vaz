# VAZ Modular → VST3 bridge (personal build)

A 64-bit, resizable **VST3** version of **VAZ Modular 3.2.5** (Martin Fay, discontinued) for Windows.

This repo contains **only the bridge code**. It does not include any VAZ Modular files. You need your own copy of the original `VazMod3.2.5.exe` installer, installed normally. The VAZ engine and editor run unchanged; this project gives them a modern VST3 front end.

## How it works

```
 DAW (64-bit)                                   VazBridge32.exe (32-bit)
 ┌──────────────────────────────┐   shared      ┌───────────────────────────────┐
 │ VazModular.vst3              │   memory +    │ LoadLibrary(VazModCore.dll)   │
 │  · VST3 buses / MIDI / state │◄── events ──► │ CreateVAZModVST(audioMaster,  │
 │  · resizable IPlugView       │               │                 mode)         │
 │  · child HWND ───────────────┼── parent of ─►│ VAZ editor window (embedded)  │
 └──────────────────────────────┘               └───────────────────────────────┘
```

* VAZ Modular is a 32-bit Delphi program, and current DAWs are 64-bit, so the engine runs in a small helper process (`VazBridge32.exe`) that ships inside the `.vst3` bundle.
* Each original stub (`VAZModularVSTi.dll`, `VAZModularEffect.dll`, `VAZModularVSTi32Out.dll`) is a 91 KB loader. It reads `HKLM\SOFTWARE\VAZ\Modular\ApplicationDir`, loads `VazModCore.dll` and calls `AEffect* __stdcall CreateVAZModVST(audioMasterCallback, int mode)`. The mode is 0 for the instrument, 1 for the effect and 3 for 32-out; I confirmed these by disassembling and diffing the three stubs. The bridge makes the same call directly, so one helper serves all three variants.
* Audio, MIDI, transport/tempo, automation and patch state cross the 32/64-bit boundary through one shared-memory block, and its layout is checked with `static_assert`s at compile time.
* The VAZ editor is opened as a cross-process child of the plugin's window.

### What you get in the DAW

| VST3 plugin | Original | I/O |
|---|---|---|
| **VAZ Modular** | VAZModularVSTi.dll | MIDI in → stereo out |
| **VAZ Modular 32-Out** | VAZModularVSTi32Out.dll | MIDI in → 16 stereo buses (1 main + 15 aux) |
| **VAZ Modular FX** | VAZModularEffect.dll | stereo in + MIDI → stereo out |

* **HiDPI zoom.** On a scaled monitor (125 %, 150 %, 200 % ...), every VAZ element (oscillators, envelopes, filters, knobs, menus, dialogs) is enlarged to your Windows display scale. See [Zoom](#zoom).
* **Resizable editor.** Drag the plugin window and VAZ's in-place main window follows, showing more or less of the rack. VAZ's own size grip also works: its resize requests (`audioMasterSizeWindow`) are passed on to the DAW. The window size is saved with the project.
* **State**: the full VAZ bank chunk is saved and restored in the project. If the engine ever fails to start, the stored state is passed back to the DAW unchanged instead of being wiped.
* **MIDI CC, pitch bend and aftertouch** reach VAZ through VST3 MIDI mapping on all 16 channels, so VAZ's *Learn MIDI* still works.
* **Tempo sync**: play state, tempo, PPQ position, bar position, loop and time signature are passed through for VAZ's sequencers and tempo LFOs.
* **Crash isolation**: if VAZ crashes, the DAW keeps running. The plugin goes silent and shows the error.

## Install

1. **Install VAZ Modular 3.2.5** with the original installer. Use the default location (`C:\Program Files (x86)\VAZ Modular`) and enter your name and serial when asked. The bridge finds VAZ through the registry key the installer writes. You don't need to copy the old VST2 DLLs anywhere.
2. **Get the VST3 bundle.** Either:
   * download the `VazModular.vst3` artifact from this repo's **Actions** tab (latest green run), or
   * build it yourself (see below).
3. Copy the whole `VazModular.vst3` folder to `C:\Program Files\Common Files\VST3\`.
4. Rescan plugins in your DAW.
5. Recommended: inside VAZ, open **Options → Preferences → Plugin** and set **Embed Main Window = Always**. With "Never", VAZ shows a small splash with a "Show VAZ Modular" button that opens a separate floating window, which still works but isn't embedded.

If VAZ is installed somewhere unusual, create `VazBridge.ini` next to `VazBridge32.exe` in the bundle (or in `%APPDATA%\VazBridge\`):

```ini
[VAZ]
Dir=D:\Synths\VAZ Modular
```

Bridge log: `%TEMP%\VazBridge32.log`.

## Zoom

VAZ draws fixed-size bitmaps and can't scale itself. Windows *can* scale it, the same way it enlarges any old program on a high-resolution screen, but only when VAZ's editor is its own top-level window.

So when your DAW draws at native resolution on a scaled monitor, the bridge shows the VAZ editor in a **borderless window glued exactly on top of the plugin area**. It follows the plugin window when you move, resize, minimize or hide it. Windows scales it to your display scale, and mouse input, popup menus and VAZ's dialogs all line up. Resizing the plugin window still shows more or less of the rack, at the zoomed size.

* The zoom factor is your **Windows display scale** for that monitor (*Settings → System → Display → Scale*). To make VAZ bigger or smaller, change it there.
* If your DAW's own plugin-scaling option is on (e.g. Ableton *Auto-Scale Plug-In Window*, Reaper's *HiDPI: unaware/scaled*, Cubase with *Enable HiDPI* off), the DAW already scales the plugin window, so the bridge leaves it embedded normally. Either way gives the same size.

Settings go in `%APPDATA%\VazBridge\VazBridge.ini` (create it; no admin needed):

```ini
[Display]
Zoom=auto        ; auto (default) = scale to Windows display scale, off = 100 % embedded
Quality=smooth   ; smooth (default) or sharp = GDI scaling, crisper text/lines (Windows 10 1809+)
```

The DAW must be restarted (or the plugin re-inserted) for changes to take effect.

## Build

**Windows (Visual Studio 2022 + CMake):**

```powershell
git clone --recursive https://github.com/tcodenys-byte/vaz
cd vaz
powershell -ExecutionPolicy Bypass -File build.ps1            # -> build\plugin\VST3\VazModular.vst3
powershell -ExecutionPolicy Bypass -File build.ps1 -Install   # also copies to Common Files\VST3 (admin)
```

**Linux cross-compile (MinGW-w64):** `./build-mingw.sh`

Each push also builds the bundle on GitHub Actions (`windows-latest`, MSVC).

## Layout

```
common/vb_ipc.h      shared-memory protocol (identical 32/64-bit layout, static_asserted)
common/vst2abi.h     independently written VST2 ABI declarations (no Steinberg VST2 SDK)
host32/main.cpp      VazBridge32.exe: loads VazModCore.dll, audio thread, editor container
plugin/              64-bit VST3 plugin (VST3 SDK, MIT) - processor, IPC client, resizable view
external/vst3sdk     Steinberg VST3 SDK (git submodule, MIT licence)
```

## Limitations and notes

* **Not yet tested in a DAW.** Both halves build cleanly, with matching layouts checked at compile time, but the first real run happens on your machine. If something misbehaves, `%TEMP%\VazBridge32.log` is the first thing to look at.
* In zoom mode the VAZ editor is a separate (owned) window, so clicking into it makes the DAW's title bar look inactive, and during a fast window drag it can trail by a frame. Set `Zoom=off` to go back to plain embedding at 100 %.
* VST2 plugins loaded *inside* VAZ through its Plugin modules must be 32-bit, because they run inside the 32-bit bridge.
* Only 32-bit float processing is supported (all DAWs handle this).
* Personal, non-distributed use. VAZ Modular © Martin Fay / Software Technology. This repository contains no VAZ code, binaries, patches or skins.

## License

Bridge code: MIT (see `LICENSE`). VST3 SDK: MIT, © Steinberg Media Technologies.
