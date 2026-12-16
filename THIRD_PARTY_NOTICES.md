# Third-Party Notices & Legal Disclaimer

## Game files and binaries (not included)

This repository contains **no** copyrighted files from *BioShock Infinite* (2K Games / Irrational Games / Take-Two Interactive): no game executables, DLLs, `.upk`/`.tfc` cooked Unreal Engine 3 packages, textures, sounds, Bink videos, shaders, saves, language files, and no AOT machine code translated from the game.

To run the prebuilt clean-room **Lazy-JIT APK**, or to build your own **Self-Build AOT APK**, you must supply your own legally owned Windows PC copy of **BioShock Infinite** (Steam / GOG / retail Win32 build). Everything derived from your copy stays on your machine (`work/`, `out/`) and on your device. **Do not upload or redistribute game assets or AOT APKs compiled from your copy of the game.**

---

## Included in this repository

| Component | Where | License |
|---|---|---|
| Clean-room x86-32 → ARM64/x86-64 Lazy JIT & AOT compiler (`ac-jit`, `bsi-aot`) built on Cranelift + `iced-x86` | `jit/` | MIT (Cranelift: Apache-2.0 with LLVM-exception; `iced-x86`: MIT) |
| Direct3D 11 / DXGI guest COM bridge and DXVK Native build scripts | `gfx/d3d11/`, `gfx/dxvk/` | MIT |
| Vulkan headers (`vulkan_android.h`, `vulkan_xlib.h`) | `gfx/dxvk/include/` | Apache-2.0 (© The Khronos Group Inc.) |
| Clean-room Win32 / UCRT / MSVCP140 / XAudio2 / DirectSound / offline Steamworks shims | `runtime/` | MIT |
| Android launcher, SAF importer, on-demand Vulkan driver loader & gyro-aiming host | `android/` | MIT |
| Gradle wrapper | `android/gradlew`, `android/gradle/wrapper/` | Apache-2.0 (© Gradle Inc.) |

## Fetched at build time (`tools/fetch_deps.sh`)

| Component | Version | License |
|---|---|---|
| [pcrecomp](https://github.com/sp00nznet/pcrecomp) (`runtime/recomp32` headers) | `35548b8` | MIT |
| [dxvk-native](https://github.com/Joshua-Ashton/dxvk-native) (Direct3D 11 + DXGI → Vulkan) | `native-1.9.2b` (`c8dc91fa`) | zlib/libpng |
| [libadrenotools](https://github.com/bylaws/libadrenotools) (optional Adreno custom Vulkan driver loader) | pinned | MIT |
| [lsfg-vk-android](https://github.com/GameNative/lsfg-vk-android) (optional frame generation engine, `libbsrframegen.so`; with its `dxbc`, `pe-parse`, `toml11` and `volk` submodules) | `437208aa` | MIT (dxbc: zlib/libpng) |

The engine contains no shader of *Lossless Scaling*. They are read at run time from the user's own `Lossless.dll`, which is never bundled or downloaded.

## Optional runtime Vulkan drivers (not bundled)

No Mesa Turnip binary is bundled in the repository or inside `jniLibs/`. Users on Qualcomm Adreno 6xx/7xx/8xx devices can optionally download the latest Mesa Turnip release (`DD-Turnip-Emu`, MIT/Mesa license) on demand from [Droid-Deck/Drivers](https://github.com/Droid-Deck/Drivers) or import any compatible Adrenotools driver package via Android SAF inside the launcher.

## Build-time tooling (`build/Dockerfile`)

- **Android SDK / NDK r27 (`27.3.13750724`) / CMake 3.31.6** — Apache-2.0 / Android SDK License
- **Rust / Cargo** — MIT / Apache-2.0
- **OpenJDK 17** — GPL-2.0-with-classpath-exception
- **glslang / SPIRV-Tools** — BSD-3-Clause / Apache-2.0

## Trademarks

*BioShock* and *BioShock Infinite* are trademarks of Take-Two Interactive Software, Inc. / 2K Games. This project is an independent, unofficial recompilation and compatibility layer and is not affiliated with, endorsed, or sponsored by Take-Two Interactive, 2K Games, Irrational Games, or Valve.
