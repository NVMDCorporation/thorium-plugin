<img src="packaging/art/plugin.png" width="128" alt="">

# Thorium

Vintage lenses, anamorphics and cinema filters for video and photos, as a plugin for
the programs you already use. Free and open source.

| Works in | Linux | Windows 10 and 11 | Mac (Apple Silicon) |
| --- | :---: | :---: | :---: |
| DaVinci Resolve | ✓ | ✓ | ✓ |
| Premiere Pro | | ✓ | ✓ |
| Lightroom Classic | | ✓ | ✓ |
| Capture One | | ✓ | ✓ |

**This is an alpha.** Thorium is a free, open source project that aims to match the real
lenses as closely as the available data allows. It is not perfect: some looks will be off,
and more will be built and corrected as it goes. If a lens looks wrong to you, or you have
better data for one, please [open an issue](https://github.com/NVMDCorporation/thorium-plugin/issues).

## Install

Click a file to download it. The installers are not signed yet, so
Windows and macOS warn before opening them.

For DaVinci Resolve:

| System | File | How |
| --- | --- | --- |
| Rocky Linux 8 | [`Thorium-0.2.15-RockyLinux.rpm`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.15/Thorium-0.2.15-RockyLinux.rpm) | Double-click, or `sudo dnf install ./Thorium-0.2.15-RockyLinux.rpm` |
| Arch Linux, CachyOS | [`Thorium-0.2.15-Arch.pkg.tar.zst`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.15/Thorium-0.2.15-Arch.pkg.tar.zst) | `sudo pacman -U Thorium-0.2.15-Arch.pkg.tar.zst` (`sudo pacman -R thorium-ofx` to uninstall). If you used the `.run` file before, run it with `--remove` first |
| Other Linux | [`Thorium-0.2.15-Linux.run`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.15/Thorium-0.2.15-Linux.run) | `sudo bash Thorium-0.2.15-Linux.run` (add `--remove` to uninstall) |
| Windows 10 and 11 | [`Thorium-0.2.15-Windows-Setup.exe`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.15/Thorium-0.2.15-Windows-Setup.exe) | Double-click |
| Mac (Apple Silicon) | [`Thorium-0.2.15-Mac.pkg`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.15/Thorium-0.2.15-Mac.pkg) | Double-click |

Restart Resolve. Thorium is in Effects, OpenFX.

For Premiere Pro:

| System | File | How |
| --- | --- | --- |
| Windows 10 and 11 | [`Thorium-0.2.15-Premiere-Windows-Setup.exe`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.15/Thorium-0.2.15-Premiere-Windows-Setup.exe) | Double-click |
| Mac (Apple Silicon) | [`Thorium-0.2.15-Premiere-Mac.pkg`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.15/Thorium-0.2.15-Premiere-Mac.pkg) | Double-click |

Restart Premiere. Thorium is in Effects, Video Effects, NVMD Corporation.

For Lightroom Classic:

| System | File | How |
| --- | --- | --- |
| Windows 10 and 11 | [`Thorium-0.2.17-Lightroom-Windows-Setup.exe`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.17/Thorium-0.2.17-Lightroom-Windows-Setup.exe) | Double-click |
| Mac (Apple Silicon) | [`Thorium-0.2.17-Lightroom-Mac.pkg`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.17/Thorium-0.2.17-Lightroom-Mac.pkg) | Double-click |

Restart Lightroom Classic. Right-click a photo and choose Edit In, Thorium. If Lightroom
is set to store presets with the catalog, add Thorium by hand under Preferences,
External Editing.

For Capture One:

| System | File | How |
| --- | --- | --- |
| Windows 10 and 11 | [`Thorium-0.2.17-CaptureOne-Windows-Setup.exe`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.17/Thorium-0.2.17-CaptureOne-Windows-Setup.exe) | Double-click |
| Mac (Apple Silicon) | [`Thorium-0.2.17-CaptureOne-Mac.pkg`](https://github.com/NVMDCorporation/thorium-plugin/releases/download/v0.2.17/Thorium-0.2.17-CaptureOne-Mac.pkg) | Double-click |

Right-click a photo and choose Edit With, Thorium.

In both, Save puts the result back where the photo came from, and opening that photo in
Thorium again brings the settings back. The two are separate: each one only sets up its own
program, and you can install either or both. They replace the single photo installer of 0.2.16.

What to know about the photo versions:

- Work on copies until you trust it.
- A 24 megapixel photo needs about 4 GB of memory, 45 megapixels about 7 GB and
  100 megapixels about 15 GB.

## Build

[`tools/build.sh rocky`](tools/build.sh), `tools/build.sh windows` (both on Linux) or
`tools/build.sh mac` (on a Mac) downloads what it needs, builds, tests and
leaves the installer in `build/out`. Nothing builds by itself. The [Release](.github/workflows/release.yml)
workflow, started by hand, does this for Linux and Windows and posts the Resolve
installers. The Mac installers are built on a Mac and added by hand.

The Premiere version needs two free downloads from Adobe's developer site, the
After Effects SDK and the Premiere Pro C++ SDK. Set `AE_SDK` and `PREMIERE_SDK`
to the unpacked folders, and `windows` and `mac` make both installers. Adobe
allows giving away the finished plugin but not its SDK files, so never add those
to this repository.

## Where things are

| | |
| --- | --- |
| [`data/lenses.txt`](data/lenses.txt), [`data/filters.txt`](data/filters.txt) | The library. Adding a lens is one line here, no code |
| [`data/designs.txt`](data/designs.txt) | Published lens designs from patents, and which of our lenses use them |
| [`tools/optics/`](tools/optics) | Traces light through those designs at every stop and writes [`data/optics.txt`](data/optics.txt), which the plugin reads |
| [`src/kernels.cl`](src/kernels.cl) | All image maths, one source for Metal, CUDA, OpenCL and the processor |
| [`src/engine.*`](src/engine.cpp) | Runs the kernels in order. Knows nothing about Resolve |
| [`src/backend_*`](src) | One per kind of graphics card |
| [`src/depth.*`](src/depth.cpp) | Built-in depth map |
| [`src/lensmenu.*`](src/lensmenu.cpp) | The lens menus of both versions: type, manufacturer, lens, focal length, aperture |
| [`src/plugin.cpp`](src/plugin.cpp) | The Resolve side: controls and viewer handles |
| [`premiere/controls.*`](premiere/controls.cpp) | The Premiere control panel, without any Adobe code |
| [`premiere/effect.cpp`](premiere/effect.cpp), [`gpu.cpp`](premiere/gpu.cpp) | The Premiere side: on the processor, and on the graphics card |
| [`photo/`](photo) | The photo version: one window that both photo programs open. `app` is the window, `darkroom` runs the engine on a photo, `color` and `picture` keep its colors and camera data |
| [`tests/`](tests) | Engine tests, tiny hosts that run the real plugin files, and `render` for one picture |
| [`packaging/`](packaging) | Installers. `art/make.py` makes their pictures from `art/icon.svg` and `icon-small.svg` |

`engine`, `lensdb` and `depth` form a library without any Resolve code, so other
hosts can use it.

In Premiere the graphics card is used through CUDA, OpenCL or Metal. When Premiere
runs on DirectX, the processor does the work instead. After Effects does not list
the plugin.

The product name is set once, at the top of [`CMakeLists.txt`](CMakeLists.txt).

## Where the looks come from

Every lens in the menus has data of its own behind it, from one or more of these:

* **Measurements** (65 lenses): published test charts, lab tests and test photos of that
  very lens. They give the shape, the edge and the texture inside blurred lights from the
  centre to the corner, colour, distortion, and dark corners at each stop. They win over
  everything else. Each is a `@measured` line in [`data/lenses.txt`](data/lenses.txt),
  with its source.
* **Its design** (102 lenses): light is traced through the lens's own patent, or one of
  the same construction, at every stop of the aperture. The slow part happens once, on
  a computer with Python, so a traced lens previews as fast as any other.
* **Reviews and test frames** of that lens, matched by eye.

Lenses without such data are left out of the menus until there is some: the `@waiting`
lines in the same file. A project that already uses one still opens with it. To bring
one back, add its `@measured` line and take it off the list.

Thorium is about old glass. Lenses made since 2005 are not added, and the ones it
once had are on the last five of those lines, for projects that use them.

The colour of a lens is worked out from how yellow its glass has turned and how
many coated surfaces it has. Flares change colour with the angle of the light the
way a coating does, starting from the flare colour that published tests describe.
The anamorphic sets with stills of a lamp to measure (`@flare` lines) draw the streaks
and reflections of those stills, each focal length its own.

Flares come from direct light: small, close to clipping, brighter than all around it.
**Use Flares** turns them all off and keeps your settings. Text, screens, windows, the sky and pale clothes do not flare. **Flares From** in the
Flares group turns that to manual: put up to eight lights where you want them, each
with its own size, brightness, warmth, streaks and reflections. The crosshair locks
onto the light point near it and follows it, and the flare fades while something covers the
light. **Track** (Resolve) follows a light that travels far through the whole clip and
leaves keyframes. A light can also be always on, without one in the picture.

Haze and glow are matched by eye. Lenses without a traced design change with the
aperture the way the traced ones do on average.

## Sources

**Special thanks to William J. Claff** and his Optical Bench at
[photonstophotos.net](https://www.photonstophotos.net/), © William J. Claff. He has collected
hundreds of historic lens designs, worked out which real lens each patent belongs to, and
made them all free to explore. If you like knowing why an old lens looks the way it does,
go and spend an evening there.

What Thorium uses: the lens designs are numbers from published patents (curves, spacings
and glass types). Which patent belongs to which lens, and the width of a glass element
where its patent gives none, follow the Optical Bench. The site has no part in this
plugin and does not endorse it.

Most measurements come from the lens tests and test charts of
[phillipreeve.net](https://phillipreeve.net), [OpticalLimits](https://opticallimits.com)
and [ShareGrid](https://www.sharegrid.com/learn/bokeh-chart). They have no part in this
plugin either. Each measured lens names its own source on its `@measured` line in
[`data/lenses.txt`](data/lenses.txt).

The anamorphic flares were measured in ShareGrid's lens flare stills, contrast in its color
charts, and the color of four aged lenses by [mbphotox](https://mbphotox.wordpress.com). None
of their pictures are in this repository, only numbers worked out from them.

## Lens names

Lens names say which lens a look is matched to. They are trademarks of their
owners. This plugin is not affiliated with or endorsed by the lens makers, and
uses none of their logos. The plugin and its installers say the same.

## Privacy

Thorium works offline. It makes no internet connections and reports nothing to anyone.
ONNX Runtime, which runs the depth map, can report to Microsoft in some of its versions.
The ones Thorium uses are made without that, and the build stops if one is not.

## License

Thorium is open source under the [Mozilla Public License 2.0](LICENSE). You may use,
change and share it, also inside other software. If you give out changed versions of
these files, share your changes to them under the same license.

[`THIRD_PARTY.txt`](THIRD_PARTY.txt) lists everything included that others made, with full license
texts: OpenFX (BSD 3-Clause), ONNX Runtime (MIT) and Depth Anything V2 Small
(Apache 2.0). The file is installed with the plugin, and so are the notices for the parts
inside ONNX Runtime. The license of Thorium does not
cover those parts, nor the lens data that comes from the sources named above.
