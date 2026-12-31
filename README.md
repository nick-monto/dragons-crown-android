# Dragon's Crown PS3 — Android Port

A native Android (arm64-v8a) runtime/port of **Dragon's Crown** for PS3 (BLUS30767, version 1.00), built on the [ps3recomp](https://github.com/soyjxck/ps3recomp) toolkit. At runtime, PPU and SPU/SPURS code from the user's decrypted `EBOOT.ELF` is translated on device by the project's AArch64 JITs, with interpreter fallbacks for unsupported or cold code. The toolkit supplies the HLE runtime, PS3 memory/SPU plumbing, and Vulkan renderer.

> **No game data is included in this repository or its APKs.** You must supply your own legally acquired copy of the game, its decrypted `EBOOT.ELF`, and a disc image at runtime.

## Features

- **Runtime PPU translation** — a direct AArch64 JIT compiles blocks from the user's EBOOT on device, with a generic interpreter fallback for unsupported instructions, VMX support, and lock-free block dispatch.
- **Runtime SPU/SPURS execution** — embedded SPU programs, SPURS policy modules, tasks, and CRI ADX2 job binaries are translated/interpreted on device from the user's EBOOT; no SPU code is lifted at build time.
- **Native Android runtime** — arm64-v8a, Android 12+ (API 31), Vulkan renderer, 60 Hz game clock.
- **Dual-screen companion deck** — on devices with a second display (such as the AYN Thor), shows the active character, items, quests, map, and skills. Touch-scrollable, and reads both save data and live game state.
- **In-game graphics and tweaks drawer** — swipe from the left edge while playing, or use **Graphics & tweaks** on the setup screen. Includes render scale (540p–1440p), FSR 1.0 / FSR 3.1 / Snapdragon SGSR2 / TAA upscalers, anisotropic filtering, V-Sync, dynamic resolution, FSR 2x frame interpolation (experimental, needs a 120 Hz display), Adreno Turbo Mode, and diagnostics toggles.
- **Custom GPU drivers** — import an AdrenoTools-format driver `.zip` and select it per install. A failed custom-driver boot automatically falls back to the system driver.
- **Performance hooks** — Android Dynamic Performance Framework hints, big/prime-core affinity for guest threads, and optional Adreno Turbo clock boost.
- **Log export** — writes boot logs and recent process-exit/ANR traces to `Downloads/DragonCrownLogs/` for troubleshooting without adb.
- **Save data and 3 save slots** — stored under the app's internal storage.

## Status — 0.1.0

Experimental release tested on the AYN Thor. Boot, menus, gameplay, audio, saves, and log export work through the runtime PPU/SPU path; performance is scene-dependent. Other arm64 Vulkan devices may work, but performance and driver behavior vary. Frame interpolation, custom driver imports, and the Android 13+ themed icon are experimental or device-dependent.

Only the **BLUS30767 1.00** release of Dragon's Crown is supported.

## Requirements

### Device

- Android 12 or newer, arm64-v8a
- Vulkan-capable GPU
- Your own legally acquired copy of Dragon's Crown for PS3 (BLUS30767 1.00), with its decrypted `EBOOT.ELF` and ISO

### Building

- Linux x64 or WSL2
- JDK 17+
- Android SDK with platform 36, build tools 36.0.0, and NDK 27.3.13750724 (`~/Android/Sdk` by default)
- CMake 3.20+, Ninja, Python 3, Git, zip, unzip

## Using the App

1. Install the APK from the releases page (or build one below).
2. Open **Dragon's Crown PS3**.
3. On the setup screen, choose your **game ISO** and your decrypted **EBOOT.ELF**, optionally manage your **GPU driver**, adjust **Graphics & tweaks**, then press **Start game**. Encrypted `EBOOT.BIN`/SELF files are rejected; select the decrypted ELF.
4. While playing, swipe from the **left edge** to open the graphics drawer. On a dual-screen device, the companion deck appears on the second display.
5. If something goes wrong, return to setup and use **Export logs**, then share the zip from `Downloads/DragonCrownLogs/`.

Your imported `EBOOT.ELF` is kept in app-private storage; the ISO is read through Android's document picker. Both remain on the device.

## Building from Source

The source tree builds a runtime that reads the user's files only after the app is installed; no game data is needed at build time:

```bash
# Configure, build, and package a debug APK
./tools/build_android.sh
```

The debug APK is written to `dist/dragons-crown-ps3-debug.apk`. `tools/build_android.sh` builds missing SDL3/glslang Android dependencies on first run.

For a **signed release build**, provide a release keystore and password and run:

```bash
export DCP3_KEYSTORE=/path/to/release.keystore
export DCP3_KEY_ALIAS=dragoncrown
export DCP3_KS_PASS='your-keystore-password'
./tools/release.sh
```

This validates the manifest/CMake version (and `RELEASE_TAG` when set), builds via `tools/build_android.sh --release`, and writes `dist/dragons-crown-ps3-release.apk` plus its `.sha256`. The script refuses to run on a dirty working tree.

A Linux host development build is available with `tools/build_host.sh`.

## Repository Layout

| Path | Purpose |
|---|---|
| `android/` | Android app: manifest, themed menu/settings/driver activities, companion-deck view, touch controls, and adaptive icon resources |
| `port/` | C/C++ runtime: Android entry, guest image loader, PPU/SPU decoders and AArch64 JITs, VMX, ISO reader, Vulkan/input glue, perf controller, and main loop |
| `patches/ps3recomp-0afae3b-dc.patch` | Port-specific fixes against the pinned ps3recomp toolkit checkout |
| `third_party/libadrenotools/` | Vendored AdrenoTools custom GPU driver loader |
| `tools/` | Setup, build, package, and release scripts |
| `THIRD_PARTY_NOTICES.md` | Third-party licenses and credits |

## Release Pipeline

`.github/workflows/release.yml` builds and publishes signed releases from tags:

- **Trigger:** push a `v*` tag (for example `v0.1.0`), or run the workflow manually with an existing release tag.
- **Runner:** GitHub-hosted `ubuntu-24.04` runner. The workflow installs JDK 17 (Temurin), Android SDK platform 36, build tools 36.0.0, and NDK 27.3.13750724, then selects that NDK explicitly. It uses the protected GitHub Environment `release` to gate publishing.
- **Runner requirements:** The workflow verifies the standard runner tools used by the build (`cmake`, `ninja`, `python3`, `git`, `zip`, `unzip`, and `gh`) before building.
- **Dependency cache:** `deps/android-arm64` is cached by `actions/cache` using the `tools/build_android_deps.sh` hash, so later releases can skip rebuilding SDL3 and glslang/SPIRV-Tools.
- **Secrets:** store `DCP3_KEYSTORE_B64` (base64-encoded release keystore) and `DCP3_KS_PASS` as **Environment secrets on the protected `release` environment**, not repository secrets, and require reviewer approval on that environment. Optional repository variables: `DCP3_KEY_ALIAS` (default `dragoncrown`). Limit `v*` tag creation with repository rulesets so a tag-triggered workflow cannot run untrusted code with release secrets.

On a tag push the workflow verifies that the tag matches `versionName` in `android/app/AndroidManifest.xml`, decodes the keystore into a private temporary file, runs `tools/release.sh`, scans the APK for game data, and creates or updates the GitHub release with the APK and its SHA-256 checksum. Temporary signing files are removed in an `always()` step.

To start a release from the command line:

```bash
git tag -a v0.1.0 -m "Dragon's Crown PS3 Android 0.1.0"
git push origin v0.1.0
```

## Game Data and Legal Notes

- This project is not affiliated with or endorsed by Vanillaware, Atlus, SEGA, Sony, or the creators of *Dragon's Crown*.
- Game assets and trademarks belong to their respective owners. The repository contains no game data, lifted code, or derived game assets; `game/`, `gamedata/`, `build/`, `deps/`, `dist/`, and common disc-image/EBOOT patterns are excluded by `.gitignore`.
- Project code is licensed under GPL-3.0 (see `LICENSE`); third-party components retain their own licenses (see `THIRD_PARTY_NOTICES.md`).

## AI Disclaimer

The code in this repository was generated using AI. It is experimental software provided as-is, without warranty; review it and test any build on your device before relying on it or distributing it.
