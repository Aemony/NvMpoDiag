# NvMpoDiag

Three small tools for Multi-Plane Overlays (MPO) on NVIDIA graphics cards. All of them ask for
administrator rights, but NvMpoMon also works without, and shows displays of other graphics cards.

- **NvMpoDiag** shows why the display driver does or does not offer MPO on each display.
- **NvMpoMon** shows the planes that displays use while it is running.
- **NvMpoConfig** changes the registry values that control MPO in the driver.

Builds are published under [Releases](https://github.com/Aemony/NvMpoDiag/releases).
`build.bat`, or `NvMpoDiag.sln`, builds them, and their tests, into `bin\`. It needs Visual Studio with the C++ tools.

## NvMpoConfig

Pick a graphics card and a preset or mode, then Apply and **restart Windows**, or use Restart driver.
That turns the screens black for some seconds, and may close applications. Remove all returns to the
driver's defaults, and Restore original to the values from before the first change. It also points out
if MPO is turned off in Windows. The values are stored in the
graphics card's driver key below
`HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}`.

| Value | Meaning |
|---|---|
| `MpoControl` | 0 driver default, 1 off, 2 several displays with a fixed split, 3 use `MpoUserControl` |
| `MpoUserControl` | Bit 0 enable, bit 1 fixed split, bit 2 dynamic sharing, bit 3 reclaim idle planes early |
| `MaxExposedPlanesPerSource` | Replaces the limit of 3 planes per display with several displays |

These are undocumented. A driver reinstall may remove them, and unsupported combinations may
cause flicker or black screens. If the screen stays black, start Windows in Safe Mode and
remove the values there.

## NvMpoDiag

Run `NvMpoDiag.exe`. The driver only answers elevated processes. It prints the driver version, the
Windows build, and for each display:

- the number of planes offered
- why MPO is refused, where the driver exports a reason
- how many outputs (display heads) the driver uses for the display
- the planes used in the last flip, with their rectangles
- what Windows reports: the number of planes, how far they can be scaled, and their capabilities,
  with the names that dxdiag uses

If the driver treats a display as a group of outputs, its fastest mode is printed, as that is the likely
reason. Overrides of the EDID of a display are pointed out.

It points out if Windows and the driver disagree, if a setting of Windows affects MPO (see below), and
if the displays are turned off to save power, as Windows then does not report MPO. What Windows reports is also printed for drivers that cannot be asked.

For each graphics card, it prints the hardware scanout planes, and how many of them are assigned
to displays for MPO. The driver only assigns planes with a scaler to displays with MPO, including
for their desktop, but does not report how many have one. The registry values that NvMpoConfig
changes are printed as well. If it changed them since the driver was started, the values from before
that are printed too, as those are likely in effect.

| Option | Effect |
|---|---|
| `--verbose` | Also print the individual fields |
| `--json` | Print JSON instead of text |
| `--output <file>` | Write the JSON to a new file instead, for callers that cannot read the output of an elevated process |
| `--report <file>` | Also write everything to a new file for bug reports: the text, the JSON and the answers of the driver. It names the displays and graphics cards. |
| `--dump <prefix>` | Save the raw answers as `<prefix>_<monitor>_<display>.bin` |
| `--load <file>` | Print answers saved by `--dump` or `--report`, without contacting the driver |
| `--dry-run` | Resolve the displays but send nothing to the driver |

## NvMpoMon

Run `NvMpoMon.exe`. It shows the displays and the planes that they use now, is redrawn twice per second,
and stops when Ctrl+C is pressed:

```text
[16:15:21] NVIDIA driver 621.35, Ctrl+C stops

PGO27QFS (\\.\DISPLAY1), 2560 x 1440 @ 144 Hz: 1 of 3 planes in use
    Plane 0: 2560 x 1440 at (0, 0), dwm.exe (2040)

LG TV SSCR2 (\\.\DISPLAY2), 3840 x 2160 @ 144 Hz: 1 of 3 planes in use
    Plane 1: 1920 x 1080 at (0, 0), scaled to 3840 x 2160 (2.00x), Game.exe (4711)

NVIDIA GeForce RTX 4090: 4 planes assigned for MPO to 2 displays, 2 in use
```

`--watch` prints what NvMpoDiag does instead, and then, with the time, the planes that are offered and in use,
the planes that are assigned to displays, refusals, modes, and what Windows reports, whenever one of them changes.
It checks every second. In both cases, short changes between two checks are missed. If the driver is restarted,
its file is checked again before it is asked.

The processes come from events of Windows (ETW), as the driver does not report them. dwm.exe is the Desktop
Window Manager, which shows the desktop and everything that has no plane of its own. A process is only named
once it shows a new frame, and if Windows and the driver agree on where its plane is. There are no names
if displays are connected to several graphics cards. `--no-names` does not use the events.

If the driver cannot be asked, as it is not supported or administrator rights were declined, the planes come from
the events as well. Without administrator rights, those require membership of the Performance Log Users group.
They then are those that Windows was seen to use, so planes with a still image are missing until they change.
That is all there is for other graphics cards, in addition to the number of planes that Windows offers.

NvMpoMon opens a new window if it is started without administrator rights and they are granted. `--no-elevate` does
not ask for them, and neither does it if the output is redirected.

Only one instance can use the events at a time. If NvMpoMon is terminated, its event session continues until it is
started again, the computer is restarted, or `logman stop NvMpoMon -ets` is used.

Both modes ask the driver in the same way as NvMpoDiag, so the limitations below apply here as well.

## How it works

It sends an undocumented, driver-private `D3DKMTEscape`, command `0x06000013`, keyed on the
display's VidPn target id. The format comes from static analysis of `nvlddmkm.sys` 621.35.

Windows' part comes from `D3DKMTGetMultiPlaneOverlayCaps`. It also has counts of RGB and YUV planes,
which `NvMpoDiag --verbose` prints. NVIDIA 621.35 has no separate planes for the two. It reports the planes
beyond the first of each display for both, summed over all displays of the card.

## Settings of Windows

| Value | Key below `HKLM` | Meaning |
|---|---|---|
| `DisableOverlays` | `SYSTEM\CurrentControlSet\Control\GraphicsDrivers` | Not 0 turns MPO off. Read when a graphics card starts. |
| `OverlayTestMode` | `SOFTWARE\Microsoft\Windows\Dwm` | 1 to 3 tint overlays, 4 and above also skip the driver's checks of them, and only 5 turns MPO off. Read when the Desktop Window Manager (DWM) starts. |

These are undocumented as well, and come from static analysis of Windows build 26100.9974.
`OverlayTestMode` only affects DWM, so Windows still reports the planes with it.

## Limitations

- **Driver versions:** only 621.35 has been verified. Before anything is sent, the running
  driver's file is checked for a command with the same number, packet size, type, access
  requirement and diagnostics version, and other drivers are refused. Answers are then checked
  against what Windows reports. A layout change that passes all of that would go unnoticed.
- **Reasons:** only code `0x11` has been confirmed on real hardware. The other descriptions
  are interpretations of driver code, and some reasons are never exported.
- **Capabilities:** `MPO3` is likely what dxdiag lists as `HDR (MPO3)`. Overlay formats are not printed.
- **Risk:** it is an undocumented kernel interface. Use it at your own risk.

## License

MIT, see [LICENSE](LICENSE).
