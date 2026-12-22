> [!NOTE]
> **Built with [Claude Code](https://claude.com/claude-code).** The code in this repository was written by
> Claude, Anthropic's AI coding tool, directed and tested along the way by
> [@nexusxdhd](https://github.com/nexusxdhd). It has only been run in VirtualBox. Use it on machines you
> can afford to reinstall.

# 31xpsetup

Replaces the blue text screens of Windows XP Setup with Windows 3.1, the way Windows 98 and Me Setup did it.

This is not a skin. The Windows 3.1 on the Windows 98 CD really runs during XP's text-mode setup, as a
native NT program, and XP's own `setupdd.sys` does the installing behind it, unmodified.

![The welcome screen: a Windows 3.1 window on the Windows XP Setup background](docs/welcome.png)

## Screenshots

| Copying files | The CD is missing |
| --- | --- |
| ![Copying files, with a billboard and progress bar](docs/copying.png) | ![A message box asking for the Windows XP CD](docs/insert-cd.png) |
| **A file can't be copied** | **Recovery Console, after 3.1 has quit** |
| ![A gray window with Retry, Quit and Skip File buttons](docs/copy-problem.png) | ![The text-mode Recovery Console after running chkdsk](docs/recovery-console.png) |

## What it does

- **Clean install:** every setup question is a Windows 3.1 window with mouse support, on XP's own 16-colour
  setup background. XP's billboards change while files are copied.
- **Problems while copying:** a missing disc and a file that can't be copied get windows in the style of
  Windows 98 Setup, using setupdd's own wording.
- **Upgrade from inside Windows:** setupdd draws its own 16-colour screen, so 3.1 stands aside for it.
- **Recovery Console:** Repair ends Windows 3.1 and gives setupdd its real text screen back.

## How it works

| Part | What it is |
| --- | --- |
| `emu/` | A small 386 PC emulator in C, with enough BIOS, DOS and XMS to run Windows 3.1 |
| `host/host_nt.c` | Takes the place of `smss.exe` on the CD. Runs the emulator using only `ntdll`, does USETUP's job for setupdd on another thread, and shares the screen and keyboard with it |
| `host/host_win.c` | Runs the same emulator in a window on a normal PC, for testing |
| `fe/xpsetup.c` | The Windows 3.1 program that acts as the shell. It reads setupdd's text screen, shows it as windows, and sends keys back |
| `fe/*.py` | Take icons, pictures and text from your own CDs when building |
| `xp/mkiso.sh` | Builds the setup CD |

## Building

No Microsoft program files are included, apart from a small edited `SYSTEM.INI`. You need your own
**Windows XP Professional SP3** and **Windows 98 Second Edition** CDs. Put these in place first:

| Where | What |
| --- | --- |
| `mini/` | The contents of `WIN98\MINI.CAB`, plus `W98SETUP.BIN` from the same folder |
| `ref98/SETUPX.DLL` | From the Windows 98 `PRECOPY1.CAB` / `PRECOPY2.CAB` set |
| `xp/xp-original-tree/` | All files from the XP CD |
| `xp/XP-BOOT.IMG` | The XP CD's boot sector |
| `xp/oscdimg.exe` | Microsoft's CD image tool |

You also need the Windows Driver Kit 7.1, [Open Watcom v2](https://github.com/open-watcom/open-watcom-v2)
in `~/tools/ow2`, Python 3 with Pillow, and Git Bash. Then, in this order:

1. `build.cmd` builds the emulator and the native host.
2. `sh fe/build.sh` builds the Windows 3.1 front end.
3. `sh xp/mkiso.sh` writes `xp/nt31-xp.iso`.

## Not tested

- Real hardware
- Windows XP Home Edition
- The screen that offers to repair an existing Windows
- An error in the middle of an upgrade

## Legal

Windows is a trademark of Microsoft. The screenshots show Microsoft's artwork. This project is not affiliated with or endorsed by Microsoft. An ISO you
build contains Microsoft's files, so please don't share it.
