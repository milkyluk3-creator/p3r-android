# Modifications in this build

This folder is the full source of **P3R-Android 1.1.3.45 (8 GB / potato mode build)**. It is a **modified version** of P3R-Android 1.1.3 by ducvd89. That port is built on [Peanuts Native](https://github.com/igawa6/peanuts-native) by igawa6, which is built on [Banana Native](https://git.eden-emu.dev/moceure/BananaNative) by moceure.

- **Modified by:** Midnight Toilet Ports, with Claude (Anthropic's AI)
- **Dates of the changes:** 17 to 20 December 2026 (builds 1.1.3.1 to 1.1.3.45)
- **Licence:** unchanged, the GNU General Public License v3.0 or later ([LICENSE](LICENSE)). Some third-party parts carry their own licences, as noted in their folders and in [LICENSE-MIT](LICENSE-MIT).

Everything outside the files listed below is as it was in P3R-Android 1.1.3. Most changed lines carry a comment starting `P3R-Android` that says what changed and in which build.

## What changed

**Memory: the 8 GB "potato mode"**
- `dm/games/040091C0232EE000/game.tsv`: this build's defaults, which are lower resolution, TAA upscaling, a capped texture streaming pool, and options sized for a device with about 7.4 GiB usable RAM.
- `dm/gfx/vk_android/vka_mem.c`: placed memory pools.
  - Pools are placed on first use and their freed memory is recycled.
  - Pools are given back on a worker thread.
  - Pools whose memory the GPU read as storage or uniform buffers keep their bytes when given back. This is the 1.1.3.43 fix for missing floors and walls.
- `dm/gfx/vk_android/vka_imgmem.c`, `vka_tex.c`, `vka_texlimit.h`, `dm/gfx/nvn/hle_nvn.c`: large images, buffer textures and render targets are reused or allocated plainly, and the image cache shrinks when RAM runs low.
- `dm/gfx/vk_android/vka_pso.c`: the pipeline cache isn't saved while RAM is low.

**Game settings at run time**
- `dm/host/hle_uecvar.c`: the resolution presets hold dynamic resolution off and set `r.ScreenPercentage`, which is found while the game runs. It also caps the texture pool and never raises it.

**Graphics fixes**
- `dm/gfx/vk_android/vka_shader.c`, `vka_ctl.c`, `dm/peanuts/live_shaders.py`, `android/.../dev/peanuts/build/LiveShaders.java`: missing shaders are built on the device in batches, and a frame can wait for them.
- `dm/gfx/vk_android/vka_exec.c`, `vka_tex.c`: fixes for the over-bright lighting (the volumetric lightmap atlas).

**Diagnostics**
- `dm/gfx/vk_android/vka_nanscan.c`, `vka_draw.c`, `vka.h`, `vka_perf.c`, `selftest/thumb.comp`, `selftest/spv.py`, `vka_selftest_spv.h`: the player can mark a problem from the controller (`dm/host/hle_hid.c`). The mark records frame details and small pictures of each render pass.
- `dm/tools/mark_pictures.py`: turns those pictures in a log back into PNG files.
- `android/.../P3RReport.java`, `P3RReportShare.java`, `LogProvider.java`, `ui/StartCover.java`: a readable report of a run (slow frames, memory, crashes, shader builds, scene size) that can be shared from the menu, including the previous run's log after a crash.

**Launcher and menus**
- `android/.../GameActivity.java`, `SoloMenu.java`, `Prefs.java`, `LowRam.java`: one-screen layout, use of the fast CPU cores by default, the memory options in the menu, and notes shown after an update.
- `android/.../dev/peanuts/solo/Solo.java`, `res/drawable-nodpi/mtp_logo.png`: the Midnight Toilet Ports logo on the start screens, and a new credit line in the side menu.
- `android/app/src/icons/mtp/`: the launcher icon, which is the Midnight Toilet Ports logo on midnight blue (`-PnxIcon=mtp`, from 1.1.3.45; it was the `p3r` lettermark).
- Debug page: one-hit enemies (`dm/peanuts/peanuts.c`, `guide/EnemyTable.java`) and game speed (`dm/host/hle_os.c`).

### Files changed

```
android/app/src/main/java/dev/nxnative/android/GameActivity.java
android/app/src/main/java/dev/nxnative/android/LogProvider.java
android/app/src/main/java/dev/nxnative/android/Prefs.java
android/app/src/main/java/dev/nxnative/android/SoloMenu.java
android/app/src/main/java/dev/peanuts/build/LiveShaders.java
android/app/src/main/java/dev/peanuts/guide/EnemyTable.java
android/app/src/main/java/dev/peanuts/solo/Solo.java
android/app/src/main/java/dev/peanuts/ui/StartCover.java
dm/games/040091C0232EE000/game.tsv
dm/gfx/nvn/hle_nvn.c
dm/gfx/vk_android/selftest/spv.py
dm/gfx/vk_android/vka.h
dm/gfx/vk_android/vka_ctl.c
dm/gfx/vk_android/vka_draw.c
dm/gfx/vk_android/vka_exec.c
dm/gfx/vk_android/vka_imgmem.c
dm/gfx/vk_android/vka_mem.c
dm/gfx/vk_android/vka_nanscan.c
dm/gfx/vk_android/vka_perf.c
dm/gfx/vk_android/vka_pso.c
dm/gfx/vk_android/vka_selftest_spv.h
dm/gfx/vk_android/vka_shader.c
dm/gfx/vk_android/vka_tex.c
dm/gfx/vk_android/vka_texlimit.h
dm/host/hle_hid.c
dm/host/hle_os.c
dm/host/hle_uecvar.c
dm/peanuts/live_shaders.py
dm/peanuts/peanuts.c
```

### Files added

```
android/app/src/main/java/dev/nxnative/android/LowRam.java
android/app/src/main/java/dev/nxnative/android/P3RReport.java
android/app/src/main/java/dev/nxnative/android/P3RReportShare.java
android/app/src/main/res/drawable-nodpi/mtp_logo.png
dm/gfx/vk_android/selftest/thumb.comp
dm/tools/mark_pictures.py
android/app/src/icons/mtp/  (the launcher icon set: 2 XML icons, a colour, foreground and monochrome PNGs at 5 densities)
```

## Left out of this folder

These don't affect building this APK:
- Build output (`android/app/build`, `.cxx`, `out`, `.gradle`) and machine-specific files (`local.properties`).
- For games other than Persona 3 Reload: their shader and pipeline tables (`shader_*.tsv`, `pso_*.tsv`, `bf_want.tsv`, `dual_want.tsv`) in `dm/games/<title ID>/`. Their other profile files are kept. The APK built with `-PnxGames=040091C0232EE000` reads only Persona 3 Reload's tables.
- The documentation's screenshots (`peanuts-docs/images/*.png`, `*.jpg`).

All of these are in upstream Peanuts Native.

No game files, keys or prepared packs are included, and none are needed to build. The app prepares the game on the device from the player's own dump.

## Building

You need the Android SDK and NDK 28.2.13676358, JDK 17 or newer, and the on-device packer's stage, made on Linux by `peanuts/scripts/ondevice-stage.sh` (see `peanuts-docs/development/android/TESTING.md`). Then, from `android/app`:

```
ANDROID_HOME=<sdk> ANDROID_NDK_HOME=<sdk>/ndk/28.2.13676358 ./gradlew apk --no-daemon \
  -PnxApp=peanuts -PnxAppId=p3r -PnxPackage=com.cid.p3r.lowram "-PnxLabel=Persona 3 Reload (8GB)" \
  -PnxGames=040091C0232EE000 -PnxIcon=mtp -PnxVersion=1.1.3.45 -PnxSolo=true \
  -PnxPackStage=<stage folder>
```

The APK is written to `android/app/out/nxnative-android-peanuts.apk`.
