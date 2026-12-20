<h1 align="center">Fast Nation</h1>

<p align="center"><img src="assets/screenshots/title-screen.jpg" alt="Dead Nation: Apocalypse Edition title screen"></p>

Fast Nation lets you play Dead Nation on Windows and Linux PCs. From the same developer that made the original Dead Nation and God of War 3 builds for the PlayStation 4 emulator shadPS4, and the separate [GoW3 rehooked](https://github.com/cuesta4/GOW3rehooked) project.

No game code or assets are included. You need your own copy of the game.

<p align="center">
  <br>
  <a href="https://github.com/cuesta4/fastnation/releases/latest">
    <img src="assets/download-button.svg" alt="Download latest release" width="286" height="58">
  </a>
  <br><br>
</p>

> [!IMPORTANT]
> Fast Nation is independent from shadPS4. Please don't bother the shadPS4 devs with questions or bug reports about it. Use the [Issues](../../issues) page of this repository.

<p align="center">
  <a href="#requirements">Requirements</a> · <a href="#installation">Installation</a> · <a href="#performance">Performance</a> · <a href="#settings">Settings</a> · <a href="#controls">Controls</a> · <a href="#trophies">Trophies</a> · <a href="#reporting-bugs">Reporting bugs</a> · <a href="#building-from-source">Building</a> · <a href="#credits">Credits</a> · <a href="#license">License</a>
</p>

<p align="center"><img src="assets/screenshots/gameplay.jpg" alt="Gameplay on a night street, next to a police car and a shop gate"></p>

## Requirements

- Dead Nation for PS4, CUSA00236 or CUSA00176, version 1.03, extracted (not a package file)
- Windows 10 or 11, or Linux x86-64
- A CPU with AVX2 (Intel 4th-generation Core or AMD Ryzen 1000 and newer). The experimental AVX1 build is for older CPUs.
- A graphics card with Vulkan 1.3 and up-to-date drivers

The graphics card and driver also need:

- `VK_EXT_depth_clip_control`
- `VK_KHR_push_descriptor`
- `VK_EXT_conditional_rendering`
- Sparse buffer residency
- `VK_KHR_maintenance5`, for Radeon on Linux

`VK_EXT_shader_object` is optional, but desirable, since it gives a better experience with less shader stutter. GPUs without it, such as AMD Vega and Polaris or Intel UHD Graphics, run on experimental fallbacks. Intel Arc and Xe are untested.

## Installation

1. Download the ZIP for your system from the [Releases](../../releases/latest) page. Pick the `-AVX1` one only if your CPU lacks AVX2.
2. Extract it into the game folder, next to `eboot.bin`.
3. Run `fastnation.exe` on Windows or `./fastnation.AppImage` on Linux.

On Linux, run `chmod +x fastnation*.AppImage` if the files are not executable. Without FUSE, start with `APPIMAGE_EXTRACT_AND_RUN=1 ./fastnation.AppImage`.

Fast Nation keeps settings, saves, logs, the shader cache and everything else in `_fastnation_`, inside the game folder.

## Performance

Performance measured on a Ryzen 5 5600 and an RTX 3060.

<table>
  <tr>
    <td width="50%"><img src="assets/screenshots/performance-4k.jpg" alt="4K gameplay running at 83 FPS"></td>
    <td width="50%"><img src="assets/screenshots/performance-480p.png" alt="480p gameplay running at 345 FPS, with the FPS overlay"></td>
  </tr>
  <tr>
    <td align="center">4K: 83 FPS, 12.9 ms</td>
    <td align="center">480p: 345 FPS, 3.1 ms</td>
  </tr>
</table>

## Settings

Change the settings in the game's menus. Defaults are in **bold**.

<table>
  <tr>
    <td width="50%"><img src="assets/screenshots/main-menu.jpg" alt="Main menu, with Quit Game added below Gallery"></td>
    <td width="50%"><img src="assets/screenshots/video-output.jpg" alt="Video output page"></td>
  </tr>
  <tr>
    <td width="50%"><img src="assets/screenshots/graphics-settings.jpg" alt="Graphics settings page"></td>
    <td width="50%"><img src="assets/screenshots/audio-settings.jpg" alt="Audio settings page, with Vibration and Silence on background"></td>
  </tr>
</table>

Restart the game to apply video and graphics changes. Audio, DLSS preset, FSR version and Sharpening change right away.

### Video output

**Options → Display settings → Video output**

| Option | Choices | Notes |
| --- | --- | --- |
| Display mode | Windowed, **Borderless**, Full screen | |
| Resolution | 854x480, 1280x720, **1920x1080**, 2560x1440, 3200x1800, 3840x2160 | |
| Frame rate | 30, 40, **60**, 120, 144, 180, 240, 480 FPS | |
| VSync | **FIFO**, Mailbox, Disabled | FIFO is regular VSync. Disabled may tear. |
| VRR | **Disabled**, Enabled | For G-SYNC and FreeSync displays. Not available in windowed mode. |
| NVIDIA Reflex | **Disabled**, Enabled | Lowers input lag. Needs an NVIDIA GPU. |
| HDR10 | **Disabled**, Enabled | HDR must also be on for the display. |
| Scaling filter | **Bilinear**, FSR 1 / Lanczos 2 | How the picture is resized when its resolution and the display's differ. Bilinear / Bilinear uses bilinear both ways, the fastest. FSR 1 / Lanczos 2 uses FSR 1 to enlarge and Lanczos 2 to shrink, keeping more detail. |

### Graphics

**Options → Graphics settings**

| Option | Choices | Notes |
| --- | --- | --- |
| Lighting quality | **High**, Balanced | Balanced trims some lighting work. |
| Rendering quality | **Full**, Reduced | Reduced is experimental and hides the HUD. |
| Upscaler | **Off**, DLSS, FSR | DLSS needs an NVIDIA RTX card. Fast Nation greys out an upscaler whose library is missing from `_fastnation_/dlls`, next to the executable. |
| Quality mode | DLAA (DLSS) or Native AA (FSR), **Quality**, Balanced, Performance, Ultra Performance | Shown with an upscaler. |
| DLSS preset | Default, E, J, K, L, **M** | Shown with DLSS. |
| FSR version | **Auto**, or a version offered by your driver | Shown with FSR. |
| Sharpening | **Off**, 25%, 40%, 55%, 70%, 85%, 100% | Sharpening skips the HUD. |
| Texture filtering | **Default**, 4x, 8x, 16x | |

Fast Nation keeps translated shaders in `_fastnation_/shader_cache`, so later runs skip most of that work. An object may appear a moment late the first time the game draws it.

### Audio and main menu

- **Options → Audio settings** adds **Vibration** (0 to **100%**) and **Silence on background** (**Disabled** or Enabled).
- The main menu adds **Quit Game**.

To restore all defaults, close the game and delete `_fastnation_/settings/config.cfg`.

## Controls

PlayStation and Xbox gamepads work out of the box. Open **Options → Controller configuration** and pick a player to change that player's buttons or device. Player 1 plays with the keyboard and mouse or a gamepad, player 2 with a gamepad. Below the two players, **Controller in background** (**Disabled** or Enabled) keeps the gamepad working while the game window is not focused.

<table>
  <tr>
    <td width="50%"><img src="assets/screenshots/controls-gamepad.png" alt="Controller configuration with an Xbox Series X controller"></td>
    <td width="50%"><img src="assets/screenshots/controls-keyboard.png" alt="Controller configuration with keyboard and mouse"></td>
  </tr>
</table>

Keyboard and mouse defaults:

| Action | Keyboard and mouse |
| --- | --- |
| Move / aim | W A S D / mouse |
| Fire / close combat | Left button / right button |
| Reload | R |
| Throw item | Space |
| Rush | Left Shift |
| Previous / next weapon | Left / Right arrow |
| Previous / next item | Up / Down arrow |
| Quick Select 1 to 4 | Keypad 2 / 6 / 4 / 8 |
| Menus: move / change tab / confirm / back | W A S D or arrows / Q and E / Enter / Escape |

**F7** turns mouse aim off and on, **F11** toggles full screen and **Ctrl + Shift + End** quits.

Fast Nation keeps the bindings in `_fastnation_/settings/input_config/deadnation.ini`; delete it to restore all of them. They only act in gameplay: the menus keep the keys above and the gamepad's own layout. The button icons on screen follow the device in use and the bindings.

## Trophies

<p align="center"><img src="assets/screenshots/trophies.png" alt="Trophies screen listing the Dead Nation trophies"></p>

## Reporting bugs

1. Reproduce the problem on the latest release using `fastnation_debug.cmd` (Windows) or `fastnation_debug.AppImage` (Linux). The game runs slower this way.
2. For a visual bug, press **F9** while it is on screen and wait for **DEBUG DUMP SAVED**. Then quit the game normally.
3. [Open an issue](../../issues) and attach from `_fastnation_`:
   - `fastnation.log`
   - the `FASTNATION-*.zip` files from that run (all `.part` files, if split)
   - if the game crashes on Windows, the `FASTNATION-crash-*.dmp` file, zipped
4. Include the Fast Nation version, your CPU, GPU, driver and operating system, the settings you changed, and the steps to reproduce it.

## Building from source

- Windows: `./build-fast.ps1 -Release -NoDeploy`, with the Windows EWDK/LLVM toolchain.
- Linux: `bash build-fast.sh --release`, with Clang. The [workflow](.github/workflows/windows.yml) lists the packages.

## Credits

- The [shadPS4](https://github.com/shadps4-emu/shadPS4) team, for the PS4 kernel, system library and loader work this is built on.
- [Dead Nation PC](https://github.com/rcostanza/dead-nation-ps4-recomp), for the patch that fixes the slow-motion main menu.
- [LanternEngine](https://github.com/Awakenchan/LanternEngine), for its DLSS implementation used as reference.
- Third-party components: [SDL3](https://github.com/libsdl-org/SDL), [Dear ImGui](https://github.com/ocornut/imgui), [FFmpeg](https://ffmpeg.org), [NVIDIA DLSS](https://github.com/NVIDIA/DLSS), [AMD FidelityFX](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK), [FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR), [shaderc](https://github.com/google/shaderc), [glslang](https://github.com/KhronosGroup/glslang), [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools), [Zydis](https://github.com/zyantific/zydis), [Xbyak](https://github.com/herumi/xbyak), [xxHash](https://github.com/Cyan4973/xxHash), [Zstandard](https://github.com/facebook/zstd), [fmt](https://github.com/fmtlib/fmt), [magic_enum](https://github.com/Neargye/magic_enum), [stb](https://github.com/nothings/stb), [LibAtrac9](https://github.com/Thealexbarney/LibAtrac9), the [Cinzel](https://github.com/NDISCOVER/Cinzel) typeface and [Noto Sans CJK](https://github.com/notofonts/noto-cjk).

## License

Fast Nation uses the GNU GPL v2.0 or later ([`LICENSE`](LICENSE)). Third-party components keep their own licenses. [`licenses/`](licenses) holds their full texts: Apache-2.0, BSD-2-Clause, BSD-3-Clause, BSL-1.0, CC0-1.0, GPL-2.0-or-later, LGPL-2.1-or-later, LicenseRef-NVIDIA-glslang, MIT, OFL-1.1, OFL-Noto-CJK and Zlib. Each release includes `licenses/THIRD-PARTY-NOTICES.txt` with every component's copyright notice. Releases ship NVIDIA's DLSS and AMD's FSR libraries as their own binaries, under their own licenses.

Dead Nation is a trademark of Sony Interactive Entertainment. Fast Nation is not affiliated with or endorsed by Sony Interactive Entertainment or Housemarque. It comes with no warranty.
