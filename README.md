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

* **Zoom 100–300 %.** Every VAZ element (oscillators, envelopes, filters, knobs) gets bigger, independent of the Windows display scale. See [Zoom](#zoom).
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

A **zoom bar** at the bottom of the plugin window sets VAZ's size: **100 / 125 / 150 / 175 / 200 / 250 / 300 %**. You can also hold **Ctrl and turn the mouse wheel** over the editor. This works on its own and doesn't need any change to your Windows display scale. The zoom is saved per project, and the last value you picked becomes the default for new instances.

How it works:
* **At 100 %** the VAZ editor is embedded directly, exactly as before.
* **Above 100 %** the real VAZ editor runs in a window parked just beyond the edge of your desktop, where you never see it. The plugin shows a live, GPU-scaled copy of it (a DWM thumbnail, the same mechanism as taskbar previews) and sends your mouse and keyboard input to the real window, scaled back down.
* VAZ also asks Windows directly where the cursor is and where to open menus. The bridge redirects those calls inside VAZ (`GetCursorPos`, `GetMessagePos`, `WindowFromPoint`, `TrackPopupMenu`), so knob drags, patch-cable drags, right-click menus and dialogs line up with the zoomed copy. Dialogs and hints that VAZ would open off-screen are moved over the plugin window.

Optional settings in `%APPDATA%\VazBridge\VazBridge.ini`:

```ini
[Display]
ZoomPercent=150  ; default zoom for new instances (written automatically by the zoom bar)
Zoom=auto        ; at 100 %: auto = follow Windows display scale if it's above 100 %, off = never
Quality=smooth   ; Windows-scale mode only: smooth or sharp (GDI scaling)
```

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
* Zoom above 100 % is a scaled live copy with input forwarded. Mouse work (knobs, sliders, cables, menus, dialogs) is covered. Two known gaps: tooltips may not show, and the mouse-pointer shape doesn't change (it stays an arrow). If anything misbehaves at a zoom level, 100 % is the plain embedded editor.
* Zoomed graphics are smoothly scaled bitmaps, so they look slightly soft rather than redrawn sharp. VAZ's skin is fixed-resolution artwork.
* VST2 plugins loaded *inside* VAZ through its Plugin modules must be 32-bit, because they run inside the 32-bit bridge.
* Only 32-bit float processing is supported (all DAWs handle this).
* Personal, non-distributed use. VAZ Modular © Martin Fay / Software Technology. This repository contains no VAZ code, binaries, patches or skins.

## License

Bridge code: MIT (see `LICENSE`). VST3 SDK: MIT, © Steinberg Media Technologies.
