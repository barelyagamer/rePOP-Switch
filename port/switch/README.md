# reSOT for Nintendo Switch (rePOP.nro)

**State: plays in the Ryujinx emulator; console untested since the fixes.**
In Ryujinx 1.3.3 (macOS), the intro movies, title, menus and the first level
render correctly, with sound and controls. The frame rate on a real Switch at
stock clocks is not measured yet. Ryujinx runs the ARM code natively on the
Mac, so its frame rate says little about the console.

Diagnostics in `logs/xbox-retail-err.txt` (read it with `grep -a`):
- `[deko3d] perf:` frames per second and the worst frame, every 5 s.
- `[LOAD] core share:` the CPU share of each thread, every 5 s.
- `env.txt` with `RESOT_PROFILE=<secs>` writes PC-sampling profiles to
  `logs/profile-N.txt`. These are useful on the console only.
- `RESOT_FRAME_DUMP=<secs>,...` writes the presented image to `shots/`.

One NRO per Xbox target, built from the same lifted C and the same Xbox
runtime as Windows and Android. The layout of this host follows street2-nx's
`switch/` folder (libnx main loop, HID input, audio service, deko3d), adapted to
reSOT's runtime rather than street2-nx's SDK.

## Playing

1. Copy `build-switch/rePOP.nro` to `SD:/switch/rePOP/rePOP.nro`.
2. Copy your own disc files to `SD:/switch/rePOP/game/` (the folder that holds
   `default.xbe`, `prince.bf`, `VIDEO/`, `SOUND/`, ...). Only the NTSC retail
   `default.xbe` with SHA-256 `753C58B1...E379` is accepted (or the demo's, for
   a demo build). The EU disc substitution of Windows/Android is not built in:
   the NRO embeds no Xbox image.
3. Start it in **title mode** (hold R while starting a game, or a forwarder).
   Applet mode is refused: it lacks the memory.

Logs: `SD:/switch/rePOP/logs/xbox-retail-err.txt` and `-out.txt`. Shader cache:
`SD:/switch/rePOP/shadercache/` (the first start compiles shaders).
Options: `SD:/switch/rePOP/resot-options.ini` (the Android host's file format).

Controls (by position, as an Xbox pad lies under the hand): B = Xbox A (jump),
A = B, Y = X (sword), X = Y (dagger), ZL/ZR = left/right trigger (rewind /
special), L/R = white/black, + Start, - Back, sticks and stick clicks as on the
Xbox.

## Building (macOS or Linux, devkitPro in /opt/devkitpro)

```bash
port/switch/build.sh                 # xbox-retail -> build-switch/rePOP.nro
TARGET=xbox-demo port/switch/build.sh
NINJA_TARGET=resot_host_check port/switch/build.sh   # runtime + host only, fast
```

`build.sh` always uses ccache and two jobs (`JOBS=n` to change): each lifted
translation unit takes GCC 1-2 GB, so two fit beside the OS on an 8 GB machine.
It needs devkitPro's `switch-dev` (libnx, deko3d), CMake, Ninja, Python 3 and
ccache, plus the third-party sources street2-nx vendors (SDL3 headers,
SPIRV-Cross, glslang, uam) in `../switch-reference/third_party`, or set
`RESOT_SWITCH_THIRD_PARTY`. The first run builds a host `glslang` with its HLSL
front end into `build-switch-tools/`, which compiles the renderer's fixed HLSL
shaders to SPIR-V (`tools/build-native-shaders.py --spirv-only --glslang`, in
place of the Windows-only DXC/D3DCompiler).

## How it fits together

| Part | File | What it does |
| --- | --- | --- |
| Host | `src/main_switch.c` | Title-mode check, SD folders, logs, the boot sequence of `main_android.c`, the applet loop (focus, docking) |
| Guest memory | `src/memory_switch.c`, `compat/sys/mman.h` | `mmap`/`mprotect`/`memfd` for the runtime's POSIX layer: a 4 GB virtmem reservation, pages backed with heap memory mapped as code memory (street2-nx's method) |
| Register traps | `src/mmio_switch.S` | Replaces libnx's exception entry: runs the runtime's AArch64 MMIO decoder on the faulting thread's own stack and resumes it (APU, OHCI) |
| Renderer | `src/sdl_gpu_deko3d.cpp`, `src/sdl_switch.c` | The SDL3 GPU API subset `nv2a_hw_native.inc` uses, on deko3d; SPIR-V -> GLSL (SPIRV-Cross) -> DKSH (uam) |
| Shaders | `src/shader_compiler_switch.cpp` | glslang for translated vertex programs; no SPIRV-Tools |
| Input | `src/input_switch.c` | libnx HID pads -> Xbox pads, through the options' bindings |
| Audio | `src/audio_switch.c` | The APU's 48 kHz stereo frames on audout |
| Options | `port/android/src/options_android.c` | Shared with Android |

The shared runtime takes its Android (non-Windows arm64) branches on the Switch
too (`defined(__SWITCH__)` beside `defined(__ANDROID__)`), except where those use
Android-only APIs.

## Known limits (by design of the host, before any hardware testing)

- **Aliased memory.** Horizon gives a homebrew process no second writable view
  of the same memory. The Xbox RAM mirrors are therefore not mapped, and the
  tiled aperture (0xF0000000) is not a view of the contiguous window as on the
  other hosts; the log says so at start. If the game renders through the tiled
  aperture this needs a runtime-side redirect.
- **Write-only traps.** The AC'97 bus-master reset is completed by a 1 ms host
  timer instead of a write trap.
- **Frame rate.** The goal is 60 fps at stock clocks; no measurement exists yet.
  The renderer's barriers follow street2-nx's conservative policy and are the
  first place to look once it runs.
- **Licences.** street2-nx is GPL-3.0; this host borrows its approach and a few
  small pieces (pread, thread detach stub, the memory backing method), which
  should be reviewed before distributing builds (see `docs/LICENSING.md`).
