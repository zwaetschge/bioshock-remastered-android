# BioShock Remastered — Android Port (`arm64-v8a`)

[Deutsch](README.de.md)

Clean-room Win32 (`x86-32` PE32) compatibility port of **BioShock Remastered** (Unreal Engine 2.5, Direct3D 11, Steam AppID `409710`) for Android (`arm64-v8a`).

> **Legal Notice:** This repository and all prebuilt GitHub Release APKs contain **zero copyrighted game assets, zero game binaries, and zero lifted game code**. You must supply your own legal PC copy of BioShock Remastered (Steam / GOG / Epic) via the in-app importer.

## Screenshots (Real Android Hardware — Galaxy Tab S8 Ultra, Adreno 730, `DD-Turnip-Emu v1.6.0`)

| Launcher & Branding (EN/DE) | Settings & On-Demand `DD-Turnip-Emu` |
| :---: | :---: |
| ![Launcher](docs/images/launcher.jpg) | ![Settings](docs/images/settings.jpg) |

| Main Menu (`60.0 fps`) | Live 3D Gameplay — Burning Atlantic Ocean |
| :---: | :---: |
| ![Main Menu](docs/images/menu.jpg) | ![Live 3D Burning Ocean](docs/images/gameplay-ocean.jpg) |

![Live 3D Ocean Camera & Movement](docs/images/gameplay-ocean-look.jpg)

## Dual-Mode Editions

- **Clean-Room Lazy JIT APK (GitHub Release default, `./build.sh --lazy`, ~13 MiB)**: 100% clean-room APK (`0` lifted symbols, `0` game assets) with an on-device `iced-x86` + Cranelift ARM64 JIT compiler and persistent relocatable disk cache (`user/jit-cache/`).
- **Self-Build AOT APK (`./build.sh "/path/to/BioShock Remastered"`)**: Reproducible Docker build that cross-compiles your own PC `BioshockHD.exe` + `bink2w32.dll` + `fmodex.dll` + `amd_ags_x86.dll` ahead-of-time via `bsr-aot` into native ARM64 machine code with seamless Lazy-JIT fallback.

## Features

- **Graphics**: D3D11 + DXGI 1.2 (`IDXGIFactory2::CreateSwapChainForHwnd`, `IDXGISwapChain1`, `IDXGIDevice1`) → DXVK Native 1.9.2b → Vulkan, with a clean-room DXBC SM4.0 assembler & universal `ISGN`/`OSGN`/`RDEF` `D3DReflect` (`runtime/src/bsr_d3dcompiler.c`) for BioShock's inline Bink2/Flash shaders and all precompiled `ShaderCache.pcs11` 3D world shaders.
- **Dynamic Display & Aspect Ratios (4:3 / 16:10 / 31:27 / 16:9 / Ultrawide)**: Never hardcodes 16:9 — dynamically scales `Native / 1080p / 900p / 720p / 540p` to the active aspect ratio (`Auto (Device) | 4:3 | 16:10 | 16:9 | Stretch`) with full 4:3, 3:2, 16:10, and 16:9 mode enumeration in DXGI/D3D9/Win32, distortion-free centered letterbox/pillarbox (`Gravity.CENTER` over black backdrop), and 1:1 touch mapping inside the active game viewport.
- **Audio**: `fmodex.dll` (44.1 kHz stereo mixer + streaming threads) & `bink2w32.dll` → DirectSound8 software mixer (`runtime/src/ac_dsound.c`) → Android AAudio (`48 kHz` stereo float, `LOW_LATENCY`, `0` underruns).
- **Controls**: Physical/Bluetooth gamepad (`XInput` + rumble, `UseController=True` auto-enabled on Android), optional on-screen TouchPad (with menu tap pass-through & auto-hide on physical controller), and **Gyro Aiming** (`Sensor.TYPE_GYROSCOPE`, Off / While Aiming L2/LT / Always On, adjustable sensitivity & Y-invert, `0.03 rad/s` deadzone, clean `onPause` unregister).
- **Fast Android Storage / SD-Card I/O**: Thread-safe case-insensitive directory cache + negative lookup cache + 256 KiB userspace read-ahead buffer for read-only game files (`runtime/src/k32_file.c`), cutting SD-card FUSE boot times from >3 minutes to a few seconds.
- **Vulkan Drivers (On-Demand)**: Built-in 1-tap `Droid-Deck/Drivers` (`DD-Turnip-Emu` + mandatory `.sha256` verification) downloader/updater + Custom `.zip`/`.so` SAF driver import (`Auto | Turnip (DD-Turnip) | System | Custom`), with Adreno 6xx/7xx/8xx Auto-Turnip, `minApi`/`PT_LOAD` page-size pre-flight, and `.vk_boot_pending` crash-guard fallback to System Vulkan. Zero Turnip binaries are bundled in the APK.
- **Launcher**: Localized in **English** and **German** (`values-de`), 3-way game import (SAF folder, ZIP/ZIP64, direct SD/internal copy via `getExternalFilesDirs`), accessible saves (`Android/media/ch.plum.bioshockremastered/saves/`), resolution/preset/FPS/Clear-Cache settings, and 1-tap Copy Log + Export Log for GitHub (with 6-line GPU/driver/Mesa diagnostic header).

## Importing Your PC Game Files

Install the APK, open the launcher, and import your legal PC installation of **BioShock Remastered** (`Build/Final/BioshockHD.exe`, `ContentBaked/pc/`, `ShaderCache/`) via any of three ways:
1. **Pick Folder** (SAF directory picker)
2. **Import ZIP** (streaming ZIP/ZIP64 extractor — works with 23+ GB archives)
3. **Direct Copy / SD Card** — copy the game folder into `/Android/data/ch.plum.bioshockremastered/files/BioShockRemastered/` on internal storage or your microSD card (auto-detected on launch).

## GOG Edition

The GOG release of `BioshockHD.exe` is built with Visual C++ 2012 and imports GOG's `common.dll` instead of `steam_api.dll`. Import it like the Steam release. `MSVCP110.dll` from the Visual C++ 2012 x86 runtime must be next to the exe.

## Settings File (`env.txt`)

`<user dir>/env.txt` holds one `NAME=VALUE` per line and is read at every start.

| Name | Values | Effect |
|---|---|---|
| `BSR_LANG` | `english`, `french`, `german`, ... | language reported to the game (GOG) |
| `AC_JIT_STRONGMEM` | `0`, `1`, `2` | x86 memory ordering for parallel guest threads (default `2` in parallel mode) |
| `BSR_TOUCH_ALPHA` | `10`..`100` | opacity of the touch controls, percent |
| `BSR_FX` | `<sharpen> <deband> <vibrance> <curve>` | optional final image pass, e.g. `50 60 15 10`; off without it |
| `BSR_FRAMEGEN` | `0`, `2`..`4` | frame generation multiplier; off by default |
| `BSR_FRAMEGEN_FLOW` | `0.25`..`1.00` | size of the motion search; smaller is faster (default `0.70`) |
| `BSR_FRAMEGEN_FAST` | `0`, `1` | lighter variant of the shaders (default `1`) |

Frame generation uses the open source `lsfg-vk` engine and needs your own `Lossless.dll` from *Lossless Scaling* (paid, on Steam), copied to `<user dir>/Lossless.dll`. The file is never bundled or downloaded. On an Adreno 740 at 2522x1080 with the GPU capped at 550 MHz, `BSR_FRAMEGEN_FAST=0` with `BSR_FRAMEGEN_FLOW=0.45` showed about 54 fps (27 rendered) in a heavy scene.

## Building

```bash
# Clean-room Lazy JIT APK (no game files required)
./build.sh --lazy

# Local Self-Build AOT APK (from your own PC installation or ZIP)
./build.sh "/path/to/BioShock Remastered"
```

## Hardware Verification (`v0.1.0-lazy`)

Verified end-to-end on real Android hardware (**Samsung Galaxy Tab S8 Ultra / SM-X900**, Snapdragon 8 Gen 1, Adreno 730, Android 16, 4 KiB pages, microSD exFAT installation):
- **Active Vulkan Driver**: On-demand `DD-Turnip-Emu v1.6.0` (`Turnip Adreno (TM) 730`, Mesa `27.0.0-devel (dbfb907dbf)`, Vulkan `1.4.370`) downloaded & SHA-256 verified directly in the launcher; `.vk_boot_pending` cleared on `Present #1`.
- **Clean-Room Gate**: `tools/audit_clean_tree.py` PASS (`0` findings), `0` lifted symbols in `libbioshockremastered.so`, 16-KiB `PT_LOAD` & `zipalign -P 16` aligned, v2+v3 signed (`v4=false`), zero Turnip in `jniLibs/`.
- **Performance**: `60.0 fps` locked in menus & cutscenes (`present 0.1–0.2 ms`), `22–41.8 fps` in live 3D Welcome to Rapture (underwater plane crash & burning Atlantic ocean with reflections, volumetric fire, smoke, and lens water droplets at `1152×720`, `~1.35–1.47 GB` RSS, Lazy-JIT warm cache `39,132` functions).
- **Audio & Controls**: Live 48 kHz AAudio (`fmodex.dll` 44.1 kHz DirectSound8 mixer + Bink2, `0` underruns), live movement & camera look verified (`Benutze [L]` → `Verwende [R]`), clean Home → Resume Vulkan swapchain recovery.

## License

See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
