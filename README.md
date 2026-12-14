# CCD Parked State Reporter for dual-CCD Ryzen X3D processors

A tiny always-on-top overlay that shows, at a glance, what Windows is doing with the two CCDs of your dual-CCD
Ryzen X3D processor (Ryzen 9 7900X3D, 7950X3D, 9900X3D or 9950X3D).

When you play, AMD's driver is supposed to park the cores of the CCD without 3D V-Cache so your game stays on the
V-Cache CCD. It only works with the Windows *Balanced* power plan, and nothing tells you whether it actually
happened. Now something does.

It works best with multiple monitors, where it can sit on a side screen while you play, but it works just as well
on a single monitor.

![The states, on a dark and a light background](docs/states.png)

| Text | Meaning |
|---|---|
| **ALL CORES** | Nothing parked: all cores in use |
| **CCD1 PARKED** | Game mode: the CCD without V-Cache is parked, your game runs on the V-Cache CCD |
| **CCD0 PARKED** | The V-Cache CCD is parked, your game runs on the CCD without V-Cache |
| **PERFORMANCE MODE ACTIVE** | Your power plan isn't *Balanced*: core parking can't work |

## Features

- **Live CCD parking state**, read straight from Windows every second.
- **Power plan watch**: warns you as soon as a non-*Balanced* power plan disables core parking.
- **One click to fix it**: click the text to open *Graphics settings*, scrolled to the per-app settings, or
  *Power Options* when the power plan is wrong.
- **Driver update notices**: the right-click menu tells you when a newer AMD chipset driver or graphics driver
  (AMD Radeon or NVIDIA GeForce) is out, and opens the official download page.
- **Put it anywhere**: drag it anywhere, even over the taskbar, then lock it. It comes back to the same spot
  after a reboot.
- **App exceptions**: list the apps it shouldn't stay on top of. When one of them is in front of the widget, the
  widget steps aside.
- **Your words, your colors**: rename every state and pick its color in a small text file. Changes show up
  instantly. Three text sizes, aligned left, center or right.
- **Blends into your taskbar** (optional): the *Default* theme is bold outlined text, readable over anything.
  The *Windows 10* and *Windows 11* themes use the taskbar clock's own font, size and smoothing, without outline:
  *Medium* is the clock's size, *Small* and *Large* one step down and up. Their white text turns black on a light
  taskbar. The match was checked at 100 % display scaling with a dark taskbar.
- **Featherweight**: one ~280 KB native exe, no runtime to install, no admin rights, about 0.02 % of one CPU core
  and ~5 MB of RAM. It never steals focus and has no taskbar button.

## Install

1. Download this repository (*Code → Download ZIP*) and extract it.
2. Right-click `Install.ps1` → *Run with PowerShell*. It copies the widget to `%APPDATA%\CcdParkWidget`, next
   to its settings, sets it to start with Windows and starts it. No admin rights needed.

Rather not install anything? Just run `CcdParkWidget.exe` from wherever you like.
To update, simply run the latest `Install.ps1` again: your position, settings and labels are kept.
Don't want it at startup? Untick **Start with Windows** in its right-click menu.

## Use

- **Drag** the text to move it.
- **Right-click** for the menu: open Resource Monitor (its *CPU* tab shows every core, parked or not), lock
  position, theme, text size, text align, edit settings, start with Windows, diagnostics, exit, and driver updates
  when available.
- **Left-click** (position locked) to open the matching Windows settings page.

Labels and settings live in one file, `%APPDATA%\CcdParkWidget\settings.ini`: right-click → **Edit settings…**
opens it, and changes apply as soon as you save. Labels are under `[Labels]`, colors under `[Colors]` as
`#RRGGBB`. App exceptions go in `HideOver`, separated by `;` (for example `HideOver=vmconnect.exe;mstsc.exe` to
add Remote Desktop).

The theme is `Theme`: `Default`, `Windows10` or `Windows11` (also in the right-click menu).

`TextAlign` places the text in the widget, which is as wide as its longest label: `Left`, `Center` (default) or
`Right` (also in the right-click menu, under *Text align*).

## Privacy

Every 12 hours the widget reads the latest driver versions from AMD's website and NVIDIA's official driver
service. Only fixed public pages are requested: nothing about you or your PC is sent.
Set `ChipsetCheck=0` and `GpuCheck=0` in `settings.ini` to turn it off.

## Compatibility

Windows 11 64-bit (Windows 10 should work too).

In theory it works with every dual-CCD Ryzen X3D processor: the Ryzen 9 7900X3D, 7950X3D, 9900X3D and 9950X3D
all park their cores the same way, and the widget reads that state from Windows without depending on the exact
model. So far, only the 9950X3D has been tested.

## Build from source

Install Visual Studio 2022 (or Build Tools 2022) with *Desktop development with C++*, then run `build.cmd`.

## License

[MIT](LICENSE)
