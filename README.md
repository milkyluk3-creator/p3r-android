<p align="center"><img src="logo.png" width="280" alt="Midnight Toilet Ports logo"></p>

<h1 align="center">Persona 3 Reload on Android</h1>

<p align="center">A potato-mode build of the Persona 3 Reload Android port, cut down so the game fits on devices with 8 GB of RAM.<br>
<b>Project page:</b> <a href="https://milkyluk3-creator.github.io/p3r-android/">milkyluk3-creator.github.io/p3r-android</a></p>

> [!WARNING]
> **Still unstable.** This is a test build. Expect stutters, graphical bugs (missing or black floors and walls, artifacts) and the occasional crash. Save often, and keep more than one save.

> [!NOTE]
> **Potato mode on purpose.** The graphics are deliberately low (a third of the screen's resolution, upscaled, with low shadows, textures and effects) so the game runs in 8 GB of RAM.

## Download

**[P3R-Android-1.1.3.45-8GB.apk](https://github.com/milkyluk3-creator/p3r-android/raw/main/download/P3R-Android-1.1.3.45-8GB.apk)** (42 MB). [Release notes and SHA-256](download/README.md). It installs over earlier 1.1.3.x builds of this port and keeps your saves.

## Screenshots

<img src="previews/strip-mall.jpg" width="49%" alt="Iwatodai Strip Mall in the evening at 28 fps"> <img src="previews/title-screen.jpg" width="49%" alt="The title screen at 30 fps">

## What you need

- Your own dump of Persona 3 Reload for Nintendo Switch 2 (title ID 040091C0232EE000), as a `.nup` file. No game files are included or linked here.
- An Android device with a Snapdragon 8 Gen 3 (Adreno 750) or similar, 8 GB of RAM, Android 13 or newer

Tested on a Lenovo TB710FU tablet (Snapdragon 8 Gen 3, 8 GB, Android 16) with a custom Turnip driver.

## Support

The fixes in this build were worked out with Claude, Anthropic's AI. Donations pay for the Claude usage behind the next round of fixes: **[Donate Claude tokens on Boosty](https://boosty.to/mirkuruu)**

## Source code

This build's full source is in [`source/`](source/), under the GNU General Public License v3.0 or later. [`source/MODIFICATIONS.md`](source/MODIFICATIONS.md) lists every file changed from P3R-Android 1.1.3 and how to build the APK.

## Credits

- [Peanuts Native](https://github.com/igawa6/peanuts-native) by igawa6 (GPL-3.0-or-later)
- [Banana Native](https://git.eden-emu.dev/moceure/BananaNative) by moceure
- The original P3R-Android port by ducvd89
- Turnip, the open-source Adreno Vulkan driver from Mesa
- Fixes and tuning for this build by Midnight Toilet Ports, with Claude

Not affiliated with or endorsed by ATLUS, SEGA, Nintendo or Anthropic. Persona is a trademark of ATLUS.
