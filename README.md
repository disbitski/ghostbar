# Ghostbar

A tiny tray app that makes the Windows 11 taskbar see-through, so your
wallpaper shows all the way to the bottom of the screen. Your icons float right
on top of it.

![A Windows 11 desktop with an EverQuest Legends: Rulers of Kunark wallpaper. The taskbar is fully clear, so the artwork runs to the bottom edge with the taskbar icons on top.](docs/screenshots/desktop.jpg)

<sub>Ghostbar at 0% over an EverQuest Legends: Rulers of Kunark wallpaper. See [Credits](#credits).</sub>

## The story

I game on a big 4K TV from my recliner, with a lapboard for the keyboard and
mouse. I love having gaming art as my desktop background, and on a screen that
size the taskbar strip along the bottom always cut into it.

Then I updated my NVIDIA driver, and a bug left the taskbar completely
transparent for a while. The background art ran all the way to the bottom
edge with just the icons floating on it, and I loved it. Then it was gone.
So we built Ghostbar to bring that look back on purpose, and to keep it.

## What it looks like

Right-click the ghost in the tray for the menu. Choose a preset opacity, or
**Custom...** for a slider:

<img src="docs/screenshots/menu.png" alt="Ghostbar's tray menu: Enabled, Taskbar opacity with presets from 0% fully clear to 100% Windows colors plus Custom, Start with Windows, a status line reading Active: taskbar at 0% opacity, and Exit. The ghost icon sits in the tray below." width="480">

The same taskbar at three opacity levels. 0% is fully clear, and higher
levels add a tint in your theme's taskbar color:

![The same taskbar at 0%, 50% and 75% opacity, stacked. At 0% the wallpaper shows through untouched; at 50% and 75% a progressively darker tint covers it.](docs/screenshots/opacity-levels.png)

## Requirements

- x64 Windows 11 with the XAML taskbar (built and tested on 26H2, build
  26300). The current build targets Intel/AMD x64; no native ARM64 build is
  provided.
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
comes back after a fullscreen video, or when Start opens. The helper is designed
to prevent a visible flash by intercepting Explorer's own "set accent" calls for
taskbar windows and substituting the chosen transparent accent. If that hook
can't be installed, it falls back to applying the accent periodically, so a
brief frosted flash can still occur. No system files are patched: exiting the
app, or restarting Explorer, gives you the stock taskbar back.

If Explorer restarts, the app notices within a couple of seconds and re-attaches.

## Notes

- Explorer keeps the helper DLL loaded until Explorer restarts, so the DLL
  can't be deleted while it's in use. `build.cmd` renames the old one to
  `GhostbarTAP.<n>.old` and removes those on a later build.
- Debug log: create an empty file `GhostbarTAP.debug` next to the DLL,
  then restart Explorer. The helper writes `GhostbarTAP.log` there,
  listing the taskbar elements it finds.

## Human-AI Collaboration

- **Dave Isbitski ([@disbitski](https://github.com/disbitski))**: intent,
  requirements, design decisions, hands-on Windows testing, and final judgment
  about what ships.
- **Claude (Anthropic)**: AI-assisted implementation and documentation.

For me, that is the 4D loop in practice: decide what to delegate, describe the
experience, judge the result in real use, and stay responsible for what ships.

## Credits

The wallpaper in the screenshots is artwork from **EverQuest Legends: Rulers of
Kunark**, shown here just to show off Ghostbar. It belongs to its owners. Find
out more about the game at
[everquestlegends.com](https://www.everquestlegends.com/home).

## License

Ghostbar's original project code is available under the [MIT License](LICENSE).
Copyright (c) 2026 Dave Isbitski.

Third-party components retain their own licenses and notices. The MIT license
does not cover third-party artwork, game content, logos, or trademarks shown in
the screenshots, including the EverQuest Legends: Rulers of Kunark wallpaper.
Those remain with their respective owners; this repository does not grant
permission to reuse them. See [Credits](#credits) for the artwork attribution.
