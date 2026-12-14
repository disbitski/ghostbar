# Ghostbar

A tiny tray app that makes the Windows 11 taskbar background see-through, so
your wallpaper shows behind the taskbar icons. It's the same look the NVIDIA
driver glitch produced, on purpose and adjustable.

## Requirements

- Windows 11 with the XAML taskbar (built and tested on 26H2, build 26300).
- To build: the Visual Studio C++ Build Tools with the Windows SDK, for the
  helper DLL. The tray app uses the C# compiler that ships with Windows.

## Building

Run `build.cmd`. It produces `Ghostbar.exe` (the tray app) and
`GhostbarTAP.dll` (the helper that runs inside Explorer). Keep the two side by
side.

## Files

| File | What it is |
|---|---|
| `Ghostbar.cs` | The tray app (C#, .NET Framework 4.x). |
| `GhostbarTAP.cpp` / `.def` | The helper DLL that runs inside Explorer (C++/WinRT). |
| `build.cmd` | Builds both. |
| `tools/restart-and-run.ps1` | Restarts Explorer and starts Ghostbar: handy after a rebuild. |
| `tools/fullscreen-test.ps1` | Opens a fullscreen window, closes it and films the taskbar to catch any frosted flash. |

## Using it

Run `Ghostbar.exe`. The icon is a little ghost: glowing with open eyes when
Ghostbar is on, grey and asleep when it's off.
Windows 11 may put new tray icons in the `^` overflow at first; drag it onto the
taskbar to keep it visible.

- **Left-click** the icon: turns the effect on or off.
- **Right-click** the icon:
  - **Enabled**: on/off (on by default).
  - **Taskbar opacity**: 0% (fully clear, the default), 10%, 25%, 50%, 75%,
    100% (normal Windows colors), or **Custom...** for a slider.
  - **Start with Windows**: on by default (set on first run).
  - **Exit**: puts the normal taskbar back and closes.

Settings live in `HKCU\Software\Ghostbar`. The startup entry is
`HKCU\...\CurrentVersion\Run\Ghostbar`.

## How it works

The Windows 11 taskbar's frosted look comes from two layers:

1. A blur "accent" that Windows draws behind the taskbar window. This is what
   you normally see, and it's what the NVIDIA driver glitch knocked out.
2. XAML rectangles inside Explorer named `BackgroundFill` (acrylic) and
   `BackgroundStroke` (the thin line along the top).

Ghostbar asks Windows to load `GhostbarTAP.dll` into Explorer through
the XAML diagnostics API (the one Visual Studio's Live Visual Tree uses, and
the approach TranslucentTB uses). The helper hides the two rectangles. It also
swaps the accent for a transparent one, tinted with your theme's taskbar color
at the chosen opacity. At 100% it asks Explorer to redraw its normal look.

Explorer re-applies its frosted look at times, for example when the taskbar
comes back after a fullscreen video, or when Start opens. To stop that from
ever showing, the helper intercepts Explorer's own "set accent" calls for the
taskbar windows and swaps in the clear one before anything reaches the screen.
Nothing on disk is patched: exiting the app, or restarting Explorer, gives you
the stock taskbar back.

If Explorer restarts, the app notices within a couple of seconds and re-attaches.

## Notes

- Explorer keeps the helper DLL loaded until Explorer restarts, so the DLL
  can't be deleted while it's in use. `build.cmd` renames the old one to
  `GhostbarTAP.<n>.old` and removes those on a later build.
- Debug log: create an empty file `GhostbarTAP.debug` next to the DLL,
  then restart Explorer. The helper writes `GhostbarTAP.log` there,
  listing the taskbar elements it finds.

## Contributors

- Dave Isbitski ([@disbitski](https://github.com/disbitski)): idea, design, testing
- Claude (Anthropic): code
