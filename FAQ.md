# Frequently asked questions

[🇬🇧](FAQ.md) - [🇨🇿](FAQ_CZ.md) - [🇫🇷](FAQ_FR.md)

## The plugin does not start

### Incompatible d3d9.dll

The `d3d9.dll` in the RBR folder must come from the openRBRVR release. Close
RBR and reinstall openRBRVR, or extract the release into the RBR folder to
replace `d3d9.dll`. In the RSF launcher, enable Virtual Reality and select
openRBRVR.

## Can I use OpenXR instead of OpenVR/SteamVR?

Yes. Richard Burns Rally is a 32-bit application, so the active OpenXR runtime
must support 32-bit applications and your headset. SteamVR added 32-bit OpenXR
support in version 2.17. To use it, set SteamVR as your OpenXR runtime in
SteamVR settings.
See [Valve's SteamVR 2.17 release notes](https://steamcommunity.com/games/250820/announcements/detail/679635225181946199).

## Can I see my tracked hands in the cockpit?

Visual hand tracking is available in OpenXR mode when the runtime supports
`XR_EXT_hand_tracking`. Enable
`Options -> Plugins -> openRBRVR -> OpenXR settings -> Use hand tracking`
and save the plugin settings, or use these settings in `Plugins/openRBRVR.toml`.

```toml
runtime = 'openxr'

[OpenXR]
handTracking = true
```

### Quest 3 with Virtual Desktop (VDXR)

- Enable **Hands and body tracking** in the headset settings.
- In the Virtual Desktop headset app, enable **Forward tracking data to PC**
  under **Streaming** and **Hand Tracking** under **Input**.

## OpenComposite error: unsupported apptype

In the OpenComposite runtime switcher, set `RichardBurnsRally_SSE.exe` to
`SteamVR` mode to disable OpenComposite for RBR. This lets openRBRVR use its
native OpenXR implementation.

## How do I reset the VR view?

- Select `Options -> Plugins -> openRBRVR -> Recenter VR view`.
- To bind a button, use RBRControls.

## How do I move the seat?

- Bind button(s) for seat movement in RBRControls.

## The texts in RBR menus are missing

- Increase 2D resolution to 800x600 or above.

## The game is always shown on a "screen" within the VR environment

- Menus can appear on a virtual screen. If the stage also appears on a virtual
  screen, confirm that the VR runtime is installed properly.

## There is shimmering and/or flickering of certain textures

- This can happen without Anti-Aliasing and/or anisotropic filtering. Increase
  anisotropic filtering and try increasing Anti-Aliasing if your system can
  handle it.

## How do I use per-stage anti-aliasing?

- Set `antiAliasing` in a `[gfx.<group>]` section of `Plugins/openRBRVR.toml`
  and list the stage IDs under `stages`. Use `antiAliasing = 0` to disable it
  for demanding stages. See [openRBRVR.toml.sample](openRBRVR.toml.sample).

## Does openRBRVR support foveated rendering?

- Yes, in OpenXR mode with a runtime that supports quad views or works with
  the bundled Quad-Views-Foveated layer. Enable `Options -> Plugins ->
  openRBRVR -> OpenXR settings -> Use quad-view rendering`, save, and restart.
- To check that quad views are active, turn on `Debug information` and set
  `Debug info contents` to `All` under `Debug settings`. The overlay lists both
  peripheral and focus view resolutions when quad views are active.
- For advanced settings when using the bundled layer, see the
  [Quad-Views-Foveated documentation](https://github.com/mbucchia/Quad-Views-Foveated/wiki/Advanced-Configuration).

## Does this work on Linux?

- The [Linux setup guide](linux.md) documents a setup that worked with
  openRBRVR 2.2.2.
