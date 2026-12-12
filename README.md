# openRBRVR

[🇬🇧](README.md) - [🇨🇿](README_CZ.md) - [🇫🇷](README_FR.md)

![openRBRVR logo](img/openRBRVR.png)

Open source VR plugin for Richard Burns Rally.

## Installation instructions

This plugin can be installed with the official [RSF](https://rallysimfans.hu)
installer.

## Setup

Plugin settings can be changed from `Options -> Plugins -> openRBRVR` and saved
to `Plugins/openRBRVR.toml` via the menu.

## Frequently asked questions

- See the [FAQ](https://github.com/Detegr/openRBRVR/blob/master/FAQ.md).

## Build instructions (for developers only)

Install [Zig 0.16.0](https://ziglang.org/download/0.16.0/zig-x86_64-windows-0.16.0.zip) and put
`glslangValidator` on your `PATH` for DXVK shader compilation. Run `zig build`
to build the plugin and its `d3d9.dll` and install the files under `zig-out`.

For a release build, use `zig build --release=fast`. To install the build
directly into RBR, use `zig build --release=fast --prefix "/path/to/RBR"`.

The provided `Makefile` can also be used to execute these commands easier.

Run `zig build cdb` to generate `compile_commands.json` for C++ language
servers.

## Thanks

- [Kegetys](https://www.kegetys.fi/) for RBRVR, showing that this is possible.
- [TheIronWolf](https://github.com/TheIronWolfModding) for patching VR support
  for D3D9 into dxvk.
- Towerbrah for the idea to implement VR support using TheIronWolf's fork and
  the help debugging RBRHUD+RBRRX issues.
- [mika-n](https://github.com/mika-n) for open sourcing
  [NGPCarMenu](https://github.com/mika-n/NGPCarMenu) and collaborating to make
  RSF and RBRControls work with the plugin.

## License

Licensed under Mozilla Public License 2.0 (MPL-2.0). Source code for all
derived work must be disclosed.
