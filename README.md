<div align="center">

<img src="design/rare-replay.png" width="96" alt="">

# Rare Replay

Keeps NVIDIA Instant Replay on. When NVIDIA, a game or an app cuts it, Rare Replay turns it back on.

**[Install with Rare Launcher](https://github.com/1600miai-cmyk/rare-launcher/releases/latest)** · or download the Setup file of the [latest release](https://github.com/1600miai-cmyk/rare-replay/releases/latest) · Windows 10 and 11, 64-bit, no administrator rights

</div>

## How it works

- NVIDIA writes `DVR Active = true|false` to its capture log (`%ProgramData%\NVIDIA Corporation\ShadowPlay\CaptureCore.log`) every time Instant Replay starts or stops, including when it stops it by itself ("Auto-Disable IR Session").
- The guard, `RareReplayGuard.exe`, sleeps until Windows tells it that this log changed, reads only the new lines, and acts only on a new `false`. It checks again 5 seconds later, since NVIDIA also writes `false` while restarting capture, then presses your Instant Replay shortcut (read from NVIDIA's settings, Alt + Shift + F10 by default) and checks that NVIDIA confirms.
- It follows NVIDIA's log rotations (`CaptureCore.log` → `CaptureCore.old`) without losing a line.
- One more check runs 90 seconds after you log in, in case Instant Replay did not start with Windows.

## Light

- The guard is native C, about 120 KB, and uses under 1 MB of memory. It has no window, no timer and no polling loop, and runs at background CPU, I/O and memory priority.
- The Rare Replay window only shows the state and the settings. Closing it does not stop the guard. While it is minimized it stops refreshing and gives its memory back.

## Safe

- Only a real shortcut is ever pressed: two to four keys, modifiers first, then one letter, digit or F-key. Anything else in NVIDIA's settings is ignored. At most 12 presses an hour, and a 2-minute pause after 3 failed attempts.
- The guard loads DLLs from System32 only and refuses remote and low-integrity images. It is built with Control Flow Guard, CET shadow stacks, ASLR, DEP and `/sdl`.
- Updates come only from this repository's GitHub releases over HTTPS. The installer's size and SHA-256 must match what GitHub publishes before it runs.
- Everything is per user: no service, no driver, no administrator rights. Uninstalling removes the files, the shortcut and the startup entry.

## Build

```powershell
.\build.ps1 -Test
```

Needs Visual Studio Build Tools (C++), the .NET Framework 4.8 compiler that ships with Windows, and NSIS. Creates `bin\RareReplay-Setup-<version>.exe`. Releases are published with `tools\publish.ps1 rare-replay` from [Rare Launcher](https://github.com/1600miai-cmyk/rare-launcher), which adds the shared Rare install window.

| Path | Contents |
| --- | --- |
| `src/guard/guard.c` | The background guard |
| `src/app/` | The window, the updater (`Updates.cs`) and the version (`AssemblyInfo.cs`) |
| `installer/app.nsi` | Installer and uninstaller |
| `tests/guard_test.c` | Tests for the guard: log and shortcut parsing, retries |
| `tests/app_test.cs` | Tests for the window: following the log, the shortcut, the update check |
