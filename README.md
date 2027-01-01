# MPX68K

English | [日本語](README.ja.md)

A Sharp X68000 computer emulator for macOS platforms, based on the px68k emulator core.
This repository is indirectly a fork of Mr. Hissorii's [px68k](https://github.com/hissorii/px68k). Based on his source code, [Goroman](https://github.com/GOROman) converted it for iOS, and I made it works on MacOS.

## Overview

MPX68K provides authentic Sharp X68000 emulation with modern Swift UI frameworks, bridging low-level C emulation code with SpriteKit for an optimal user experience on both Apple Silicon and Intel Macs.

## Features

### Core Emulation
- **X68000 Hardware Emulation**: CPU, sound, graphics, and I/O
- **M68000 CPU**: Musashi in MC68000 mode
- **Adjustable Clock Speed**: 1 / 10 / 16 / 24 (default) / 40 / 50 MHz, run at the nominal cycle rate (16 MHz is the XVI's 50/3 MHz)
- **Emulation Speed**: Normal / Turbo 2x–5x / No-Wait for fast-forwarding (sound keeps its pitch)
- **FM Sound Synthesis**: High-quality audio via fmgen (OPM + ADPCM)
- **MIDI Output**: External MIDI or an internal SC-55 using your own ROM dumps, with configurable output delay and buffering
- **Multiple Disk Formats**: Floppy (.dim, .xdf, .2hd, .d88, .hdm) and hard disk (.hdf, .hds)
- **Interlaced Video Modes**: Rendered with alternating fields; CRTC timing derived from the guest's CRTC registers
- **Main Memory Size**: Choose the main memory size from the menu (the same SRAM setting as `SWITCH.X`)
- **Guest Power-Off**: Software power-off (`$E8E00F`) shows a POWER OFF screen until the next reset

### Storage
- **Dual FDD Drives**: Independent management of Drive 0 and Drive 1, with per-drive write-protect; image files the host won't let MPX68K write are mounted read-only
- **SASI Hard Disk**: Classic internal SASI HDD boot, with independent image mounts across HD0–HD14 (**HDD → SASI Drives**)
- **SCSI Hard Disk**: External CZ-6BS1 compatible SCSI boot (ID 0) plus additional data disks on IDs 1–6 (**HDD → SCSI Devices**), with runtime bus switching; Human68k tools (`FORMAT.X`, `SWITCH.X`, `HDID.X`) detect the board
- **SCSI-U (すかじーUくん)**: Use a physical SCSI device through the SCSI-U USB adapter
- **FLOPPY Ukun**: Read and write real 5-inch floppy disks through TNB製作所's FLOPPY Ukun (ふろっぴU君) USB FDC unit
- **Shared Folder**: Use a Mac folder as a drive in Human68k, read-only unless you allow writing, through `WindrvXM.SYS` (Windrv compatible)
- **HDD Authoring**: Create empty SASI (`.hdf`) or SCSI (`.hds`, 100 MB / 250 MB / 500 MB / 1 GB) images directly from the app, then format with `FORMAT.X` under Human68k
- **Disk State Management**: Auto-mount modes (Disabled / Restore Last Session / Smart Load / Manual) with save/restore and session info
- **Open From Anywhere**: Disk images can be opened from any folder the sandbox allows (Finder double-click, drag and drop, or the open panel); iCloud images are downloaded before loading

### Display
- **CRT Display Pipeline**: Scanlines, bloom, vignette, noise, curvature, chromatic aberration, and persistence
  - Presets: Off / Subtle / Standard / Enhanced
  - Dedicated SwiftUI settings panel (⇧⌘,)
- **Screen Rotation**: 90-degree rotation for vertical games (tate mode)
- **Background Video Superimpose**: Overlay a local video file as a luma-keyed background, with adjustable threshold / softness / intensity and a three-level video brightness
- **Screenshot & Recording**: Save the screen as PNG (⇧⌘P) or record video with sound to a `.mov` file (⇧⌘R)

### Input
- **Software Keyboard**: Open **Window → Software Keyboard** (⌥⌘K). Keys highlight while held; separate LEDs follow the guest's LED commands and remain lit after release when that mode is enabled. Hiragana and Zenkaku LEDs are green; Kana, Roman, Code Input, CAPS and INS LEDs are red. SHIFT/CTRL retain their one-click hold and double-click lock behavior. OPT.1/OPT.2 are held while the mouse button is down; a short click releases them after the double-click window (at most 0.5 s) so that a double-click locks them without an intermediate release. Click again to unlock. Host keys are released when opening the panel or leaving the emulator window, without cancelling software-keyboard locks. Switching to another app releases a key still held down with the mouse (locks stay); a machine reset releases every key, locks included, since the X68000 starts over with no keys held.
- **Keyboard & Mouse**: Full macOS-native input with SCC compatibility mode for VS.X double-click reliability
  - Select **System → US Keyboard Layout** for ANSI symbol translation. Independently configure F11–F20 in **System → Key Remapping (F11–F20)** on either JPN or US keyboards. Assignments include Ro, Roman, Opt.1/2, Help, Copy, and other X68000 keys. **Default** preserves normal behavior (F12 releases mouse capture); **Disabled** suppresses the key. An explicit F12 assignment overrides capture release; Shift-Command-M remains available to toggle capture. Keys that have never been assigned use the per-key defaults: F13 = Ro, F14 = Roman, F15 = Opt.1, and Disabled for F11, F12, and F16–F20. Assignments stored by earlier versions are kept unchanged. Settings persist across launches. Joycard mode retains its existing keyboard forwarding restrictions.
- **X68000 Mouse Capture**: Toggle with ⇧⌘M, pointer warping disabled for clean capture behavior
- **Joycard Mode**: Drive joystick port 0 from the keyboard or the on-screen joycard; printable keys then only drive the joycard
- **JoyportU Integration**: ATARI-style joystick support with Notify / Command modes
- **GameController Framework**: External MFi / Xbox / PlayStation controllers
- **Generic USB HID Joysticks**: Devices GameController doesn't surface, such as the X68000 Z JOYCARD, are read directly and merged into joystick port 0

### System & Connectivity
- **RS-232C**: Emulated as SCC (Z8530) channel A with baud-rate timing, a 3-deep receive FIFO, CTS/DSR/DCD and interrupts; connect it to a PTY, a TCP server, or a TCP client. CTS/DSR/DCD follow the host connection
- **Machine Monitor**: A SwiftUI monitor window (**Debug → Machine Monitor**, ⌥⌘M) and an optional UNIX domain socket for programmatic emulator control (see below)
- **Session State**: Secure restorable state on macOS; saved floppies and HDDs are restored through security-scoped bookmarks under the App Sandbox
- **iCloud Document Sync**: ROM and disk images sync across your devices

## System Requirements

### macOS
- macOS 12.0 (Monterey) or later
- Apple Silicon or Intel Mac
- Minimum 4GB RAM
- 1GB free disk space for ROM and disk images

## ROM Files Setup

MPX68K does not bundle ROM files. At first launch you can set up both ROMs without an original machine or select your own files.

### Required ROM Files

If IPLROM.DAT is missing, choose ダウンロード (Download) at startup to fetch Sharp’s X68000 EXPERT IPL-ROM 1.0 from retropc.net. MPX68K verifies the ROM and license text with SHA-256 and saves it only after you accept the license. You can generate substitute character glyphs from Mac fonts. This choice is remembered, and an installed CGROM.DAT takes priority.

| File | Description | Size | Required |
|------|-------------|------|----------|
| `CGROM.DAT` | Character Generator ROM | 768KB | Optional with generated fonts |
| `IPLROM.DAT` | Initial Program Loader ROM | 128KB | Yes (unless `XEIJROM.DAT` is present) |
| `XEIJROM.DAT` | Unified XEiJ ROM image (`$F00000-$FFFFFF`, includes CGROM, `$FC0000-$FDFFFF`, and IPLROM) | 1MB | Optional (preferred over `IPLROM.DAT` / `CGROM.DAT` when present) |
| `IPLROM0.DAT` | SASI-era IPL ROM (used when Storage Bus Mode = SASI) | 128KB | Optional |
| `SCSIEXROM.DAT` | External SCSI ROM (CZ-6BS1 compatible, used when Storage Bus Mode = SCSI) | 8KB | Optional (required for authentic SCSI boot) |

> **Note on `XEIJROM.DAT`**: If a valid 1MB `XEIJROM.DAT` is placed in the same folder as `IPLROM.DAT` (or standalone in the ROM folder), MPX68K uses it in preference to `IPLROM.DAT` and `CGROM.DAT`, mapping `$FC2000-$FDFFFF` (ROM Human / ROM FLOAT / ROM Debugger) as well. If the image contains a built-in `SCSIINROM` at `$FC0000-$FC1FFF`, that 8KB window is automatically masked to `$FF` so `XEiJ IPLROM 1.6` boots cleanly on MPX68K's SASI motherboard.

> **Note on SCSI ROM variants**: Only the *external* SCSI ROM (`SCSIEXROM.DAT`, "SCSIEX" type) is supported. The internal SCSI ROM (`SCSIINROM.DAT`, "SCSIIN" type) has an incompatible IOCS table layout and will not work.

### Installation Locations

Downloads and manual imports use the folder below. The legacy `Documents/X68000` folder is still searched. Generated fonts are cached under `Library/Caches/MPX68K` in the app container.

```
~/Library/Containers/NANKIN.X68000/Data/Documents/MPX68K/
├── README.txt          (auto-generated on first launch)
├── CGROM.DAT           (optional with generated fonts or XEIJROM.DAT)
├── IPLROM.DAT          (required unless XEIJROM.DAT is present)
├── XEIJROM.DAT         (optional — 1MB unified XEiJ ROM, takes priority)
├── IPLROM0.DAT         (optional — SASI IPL)
└── SCSIEXROM.DAT       (optional — external SCSI ROM)
```

### Important Notes

- **ROM license**: Review the license shown before saving the downloaded IPL-ROM. MPX68K saves a copy alongside the ROM.
- **File Names**: ROM file names are matched exactly as shown above (case-sensitive on some file systems).
- **File Integrity**: Ensure ROM files are not corrupted. The emulator will display an error if required files are missing or invalid.
- **Backup**: Always keep backup copies of your ROM files in a safe location.

### Verification

When ROM files are properly installed, the emulator will:
1. Load without ROM-related error messages
2. Display the characteristic X68000 boot screen
3. Show proper Japanese character rendering

If you see garbled text or boot failures, verify that your ROM files are correctly placed and named.

## Installation

### Building from Source
You need Apple Developer Account for using XCode and certification.

1. **Clone the repository:**
   ```bash
   git clone https://github.com/YosAwed/MPX68K.git
   cd MPX68K
   ```

2. **Open in Xcode:**
   ```bash
   open X68000.xcodeproj
   ```

3. **Build the project:**
   - Select the **X68000 macOS** scheme
   - Build and run (⌘+R)

### Dependencies
The macOS target compiles Musashi directly. C68K remains available for comparison.

## Usage

### Starting without a disk

If no startup disk is mounted after session restoration, MPX68K offers FDD 0,
FDD 1, or HDD selection. Cancelling either dialog leaves a message and a
**ディスクを選択…** button in the window. You can retry there or use the FDD/HDD
menus or drag-and-drop. Disk-picker errors remain visible with a retry option;
the startup reset runs only after media is mounted, not after a fixed delay.
Normal disk swaps after startup do not trigger this reset.

### macOS Menu Reference

#### FDD Menu
- **Open Drive 0…** / **Open Drive 1…**: Insert a floppy image
- **Eject Drive 0** / **Eject Drive 1**: Eject the inserted floppy
- **Write-Protect Drive 0** / **Write-Protect Drive 1**: Toggle the disk's write-protect tab (cleared on eject, saved with the disk state)
- **FLOPPY Ukun → Connect / Disconnect**: Hand the floppy controller to a connected FLOPPY Ukun unit, so the emulated X68000 uses the real drives attached to it; Disconnect returns to the disk images. Both reset the system
- **FLOPPY Ukun → Test Connection**: Check that the unit's two USB serial ports can be opened and identified

#### HDD Menu
- **Open Hard Disk…** / **Eject Hard Disk**: Mount or eject an HDD image on HD0 (also used by drag-and-drop)
- **SASI Drives → HD0–HD14 → Open… / Eject**: Mount or eject independent SASI images per slot (`slot = ID × 2 + unit`; enabled on the SASI bus only). Human68k requires raising the SASI HD count in SRAM (`$ED005A`, e.g. via `SWITCH.X`) to access HD1–HD14
- **Create Empty HDD…**: Generate a new empty `.hdf` image on HD0 (format later with `FORMAT.X` under Human68k)
- **Save HDD** (⇧⌘S): Flush pending writes across all mounted HDD slots back to their image files
- **Shared Folder → Choose Folder… / Allow Writing / Stop Sharing**: Choose the Mac folder that Human68k sees as a drive, and whether it may change it; see [Shared Folder](#shared-folder)
- **Storage Bus Mode → SASI / SCSI / SCSI-U**: Switch the hard disk bus at runtime
- **SCSI Devices → Open SCSI (ID 0–6)… / Eject SCSI (ID 0–6)**: Manage the external SCSI boot disk (ID 0) and additional data disks (IDs 1–6)
- **SCSI Devices → Create Empty SCSI HDD…**: Create a blank `.hds` image (100 MB – 1 GB), mount it as SCSI ID 0 and reset. A blank image boots from floppy so you can run `FORMAT.X` on it
- **SCSI-U Device → Connect SCSI-U / Disconnect SCSI-U**: Connect to the SCSI-U USB adapter; the status line shows the connection state

#### Clock Menu
- **1 / 10 / 16 / 24 (Default) / 40 / 50 MHz** (⌃1–⌃6): Change CPU clock speed
- **Normal Speed / Turbo 2x–5x / No-Wait**: Emulation speed (not saved between launches)

#### Display Menu
- **Rotate Screen** (⌘R): Toggle between landscape and portrait
- **Landscape Mode** / **Portrait Mode**: Set orientation directly
- **Take Screenshot…** (⇧⌘P): Save the current screen as PNG
- **Start Recording…** / **Stop Recording** (⇧⌘R): Record the screen and sound to a `.mov` file
  - The movie keeps the resolution in use when you confirm the save dialog. If the emulated screen changes resolution, recording continues and the new image scales to fill the frame using nearest-neighbor sampling.
- **CRT Settings…** (⇧⌘,): Open the SwiftUI CRT configuration panel
- **CRT Display Mode → Off / Subtle / Standard / Enhanced**: Quick CRT preset selection
- **Background Video → Set Video File… / Remove Video**: Pick or clear a local background video
- **Background Video → Superimpose**: Toggle luma-key overlay on/off
- **Background Video → Threshold / Softness / Intensity**: Fine-tune the luma key
- **Background Video → Video Brightness → High / Medium / Low**: Dim the background video to 100% / 60% / 30%

#### System Menu
- **Reset System**: Hard-reset the emulator
- **Reset with OPT.1 Held**: Reset as if OPT.1 were held down, so the IPL ignores the boot device set in SRAM and boots with the standard order (floppy first, falling through to the hard disk if no bootable floppy is found). OPT.1 stays down for about three seconds of emulated time
- **Use MPX68K Mouse** (⇧⌘M): Toggle X68000 mouse capture
- **Joycard Mode**: Toggle between keyboard input and joycard input
- **US Keyboard Layout**: Translate ANSI symbol keys
- **Key Remapping (F11–F20)**: Assign X68000 keys to F11–F20
- **MIDI Output → External MIDI / Internal SC-55 / Choose SC-55 ROM Folder… / SC-55 Volume… / Test SC-55 Sound**: Select and set up the MIDI destination
- **MIDI Output Delay…**: Configure MIDI output delay (applies to either destination)
- **Main Memory**: Set the main memory size (same setting as `SWITCH.X`; takes effect after Reset)
- **Delete IPLROM.DAT…**: Remove a cached IPL ROM
- **Serial Communication → Mouse Only (Default) / PTY (Terminal Access) / TCP Connection… / TCP Server… / Disconnect**: Select the RS-232C backend
  - **TCP Server…** listens on this Mac only (`127.0.0.1`) by default. Select **Allow external connections this time** to listen on all IPv4 interfaces until the server stops. Use this option only on trusted networks because the connection has no authentication or encryption. Choose **Disconnect** to stop listening.
- **Serial Communication → Original Mouse SCC (Compat)**: Enable SCC compatibility mode for VS.X double-click
- **Disk State Management → Auto-Mount Mode**: Disabled / Restore Last Session / Smart Load / Manual Selection
- **Disk State Management → Save Current State (⌥⌘S) / Clear Saved State / Show State Information**
- **JoyportU Settings → Disabled / Notify Mode / Command Mode**

#### Debug Menu
- **Machine Monitor** (⌥⌘M): Open the monitor window to inspect and edit memory and registers

#### Joycard Input
In **Joycard Mode**:
- **Arrow Keys** or **WASD**: 8-direction movement
- **X**, **Space** or **J**: Button A
- **Z** or **K**: Button B
- The on-screen joycard can also be clicked; its A/B map to X68000 triggers A/B

Physical game controllers (GameController and generic USB HID joysticks) drive joystick port 0 regardless of the input mode.

## Internal SC-55 MIDI Sound

Choose **System → MIDI Output → Choose SC-55 ROM Folder…** and select a folder
containing your own ROM dumps of an **SC-55 (firmware 1.21), SC-155 or SC-55mkII**. Loading the folder enables
the internal sound module; **Test SC-55 Sound** plays middle C. No external MIDI
hardware or virtual MIDI cable is needed. Select **External MIDI** to switch back.
The folder is remembered using a macOS security-scoped bookmark and restored on
next launch. If the folder is moved or becomes inaccessible, select it again.

| File | Required size |
| --- | --- |
| `sc55_rom1.bin` | 32,768 bytes |
| `sc55_rom2.bin` | 262,144 or 524,288 bytes |
| `sc55_waverom1.bin` | 1,048,576 bytes |
| `sc55_waverom2.bin` | 1,048,576 bytes |
| `sc55_waverom3.bin` | 1,048,576 bytes |

These names are for the SC-55. Known dumps of all three models are also recognized
by their contents, so files may keep their original names; put the three SC-55 wave
ROMs in the same folder for the SC-155. Use a matching set. Other firmware versions,
such as 1.00 and 2.00, and other Sound Canvas models are not supported.
ROMs are not supplied, downloaded, or copied into the app by MPX68K.

The existing **MIDI Output Delay…** also applies to the internal module. Adjust it
if MIDI and FM seem out of sync. **System → MIDI Output → SC-55 Volume…** opens a
live volume slider for the internal SC-55 only (0% mutes, 100% is the original
output level). The setting is saved and survives app and sound-module resets.
Use the Mac's volume controls for the overall output level.

Internal SC-55 MIDI delay is scheduled independently of screen updates, with a
24 ms audio buffer, to reduce rhythmic jitter. **MIDI Output Delay…** still sets
the fixed offset used to align MIDI with FM/ADPCM.

A system reset also reboots the internal SC-55.
The sound module uses a separate audio engine; the app's existing FM/ADPCM audio
recording tap does not currently include its output.

The sound module is MPX68K's own implementation. See `SC55Native.md` (Japanese) for
its design and known differences, and `ATTRIBUTION.md` for acknowledgements.

## Machine Monitor

**Debug → Machine Monitor** (⌥⌘M) opens a window for inspecting and editing memory and CPU registers while you develop or debug software.

### Machine Monitor Socket

The Machine Monitor socket exposes the emulator's internal state over a UNIX domain socket, allowing external tools (scripts, test harnesses, debuggers) to pause/resume emulation, read and write memory, inspect CPU registers, and hot-swap disk images — all without using the GUI.

The socket is **disabled by default**. To enable it, set the `monitorSocketEnabled` user default before launching the app:

```bash
defaults write NANKIN.X68000 monitorSocketEnabled -bool YES
```

To disable it again:

```bash
defaults delete NANKIN.X68000 monitorSocketEnabled
```

When enabled, the socket is created at launch with mode `0600` and removed on quit. The default path is `$HOME/mpx68k_monitor.sock`; for a sandboxed app, `$HOME` is the app container's `Data` directory. Set `MPX68K_MONITOR_SOCK` in the launch environment to override it. A log line confirms the resolved path:
```text
[MPX68K] Machine Monitor socket: /Users/name/Library/Containers/NANKIN.X68000/Data/mpx68k_monitor.sock
```

#### Protocol

The protocol is line-oriented UTF-8 over a streaming UNIX socket.  Each request is one `\n`-terminated line; each response ends with `OK` on success or `ERROR <message>` on failure.

| Command | Description |
|---------|-------------|
| `DIAG` | Read a boot-state snapshot without pausing |
| `PAUSE` | Pause emulation (required before writes) |
| `RESUME` | Resume emulation |
| `STATUS` | Returns `PAUSED` or `RUNNING` |
| `REGS` | Dump D0–D7, A0–A7, PC, SR (hex) (requires `PAUSE`) |
| `SETPC <addr>` | Set PC (requires `PAUSE`) |
| `SETD/SETA <n> <val>` | Set a data/address register (requires `PAUSE`) |
| `SETSR <val>` | Set SR (requires `PAUSE`) |
| `TRACE [n]` | Step instructions and print PC/opcode (requires `PAUSE`) |
| `TRACER [n]` | `TRACE` with D0/D1/A0/A1 (requires `PAUSE`) |
| `STEPTO <pc> [maxsteps]` | Step until PC reaches the target or limit (requires `PAUSE`) |
| `READ <addr> <n>` | Hex-dump `n` bytes starting at `addr` (requires `PAUSE`) |
| `READB/READW/READD <addr>` | Read byte / 16-bit word / 32-bit dword (requires `PAUSE`) |
| `WRITE <addr> <b0> [b1…]` | Write bytes (requires `PAUSE`) |
| `WRITEW/WRITED <addr> <val>` | Write word / dword (requires `PAUSE`) |
| `HW [section]` | Hardware state snapshot (requires `PAUSE`) |
| `MOUNTFDD <drive> <path>` | Hot-swap a disk image into FDD 0 or 1 (requires `PAUSE`) |
| `EJECTFDD <drive>` | Eject image from FDD 0 or 1 (requires `PAUSE`) |
| `HELP` | List the commands |
| `QUIT` | Close connection |

All addresses and values are hexadecimal.  A simple session:

```console
$ nc -U /Users/name/Library/Containers/NANKIN.X68000/Data/mpx68k_monitor.sock
PAUSE
OK
READD 00ed0018
00000080
OK
RESUME
OK
QUIT
OK
```

The server handles one client at a time. `DIAG` reads a synchronized snapshot while emulation runs; commands that access live CPU, memory, or device state require `PAUSE` first to avoid data races.

#### FDD disk swapping

`MOUNTFDD` and `EJECTFDD` (after `PAUSE`) let scripts swap floppy images into either drive without touching the GUI — useful for automating multi-disk games or running test suites that need different disk images across test cases.  The drive number is `0` or `1`; the path is an absolute path to any disk image format supported by the emulator (`.dim`, `.xdf`, `.2hd`, `.d88`, `.hdm`):

```text
PAUSE
OK
MOUNTFDD 0 /Users/you/Documents/X68000/disk1.xdf
OK
EJECTFDD 0
OK
RESUME
OK
```

#### Building with Socket Support

The socket server is compiled into `X68000 Shared/px68k/x11/winx68k.cpp`, which is already part of the "X68000 macOS" target.  No additional build steps are required — just build the project normally after enabling the feature via `defaults write`.

## File Formats

| Extension | Description | Type | Notes |
|-----------|-------------|------|-------|
| `.dim` | Standard disk image | Floppy | Most common X68000 format |
| `.xdf` | Extended disk format | Floppy | Extended capacity |
| `.2hd` | Raw 2HD disk image | Floppy | Loaded as an XDF-compatible raw image |
| `.d88` | D88 disk image | Floppy | Common retro-emulator format |
| `.hdm` | Human68k disk image | Floppy | Legacy Human68k format |
| `.hdf` | Generic hard disk image | Hard Disk | SASI / generic HDD |
| `.hds` | SCSI hard disk image | Hard Disk | SCSI HDD — auto-switches Storage Bus Mode to SCSI on open / drop |

### Hard Disk Usage

Hard disk images provide faster access and larger storage capacity compared to floppy disks:
You can make HDD image using this application, but it requires initialization by using FORMAT.X running by Human68k on the emulator.

1. **Loading HDD Images**: Use **HDD → Open Hard Disk...** or drag `.hdf` / `.hds` files to mount on HD0. On the SASI bus, use **HDD → SASI Drives** to mount separate images on HD0–HD14 (set the SASI HD count in `SWITCH.X` so Human68k recognizes additional drives). SCSI images can also be opened from **HDD → SCSI Devices → Open SCSI (ID 0)…**
2. **Performance**: HDDs offer significantly faster loading times for large applications
3. **Capacity**: Support for larger disk images suitable for complex software suites
4. **Persistence**: Use **HDD → Save HDD** (⇧⌘S) to flush pending writes for all mounted HDD slots back to disk

#### Boot Order Behavior
Unlike many emulators, MPX68K reproduces the authentic X68000 boot sequence, which is **not** simply "FDD always wins." The boot device is selected by the SRAM byte `$ED0018` — the same byte that `SWITCH.X` writes on real hardware — and MPX68K preserves whatever value you last saved. The concrete rules are:

1. **SASI mode, default SRAM (`$ED0018 = $00`, a.k.a. `STD` in SWITCH.X)**:
   - FDD Drive 0 is checked first. If a bootable floppy is inserted, it boots from FDD.
   - Otherwise, the system falls back to the SASI HDD.
2. **SASI mode, SRAM set to HDD boot (`$ED0018 = $80`, e.g. after running `SWITCH.X` → Boot Device = `HD`)**:
   - The HDD boots first even if a floppy is inserted in Drive 0. This is authentic X68000 behavior — if your HDD isn't booting when you expect the FDD to take over, check `SWITCH.X`.
   - Safety net: if the SASI image has no valid boot sector, MPX68K automatically falls back to FDD boot for that reset (logged as *"SASI boot bypass"*).
3. **SCSI mode (Storage Bus Mode → SCSI)**:
   - On reset, MPX68K forces `$ED0018 = $80` so the SCSI HDD takes priority. The IPL ROM runs its normal init and `SCSI_InjectBoot` intercepts at the right moment to hand off to the SCSI device driver.
   - If you want to boot a floppy in SCSI mode, you need to switch **Storage Bus Mode → SASI** first (or eject the SCSI device).

MPX68K keeps the SASI-mode SRAM state across resets (`"SASI SRAM restored (SWITCH.X preserved)"` in the log), so you only need to run `SWITCH.X` once to configure boot priority.

#### Recommended Usage
- **System Boot from HDD**: Run `SWITCH.X` once inside Human68k and set the Boot Device to `HD`, then reboot. From that point the HDD will boot automatically.
- **Applications**: Store large software packages on HDD
- **Development**: Use HDD for compilers and development tools
- **Games**: Multi-disk games can be consolidated onto HDD
- **Boot Override**: With `$ED0018 = $00` (SWITCH.X = `STD`), insert a system floppy in Drive 0 to boot from FDD even when an HDD is mounted

### Shared Folder

A Mac folder can be used as a drive in Human68k. The drive is read-only until you allow writing.

1. Put `WindrvXM.SYS` (by co, not included with MPX68K) on the boot disk and add `DEVICE = WindrvXM.SYS` to `CONFIG.SYS`.
2. Choose the folder with **HDD → Shared Folder → Choose Folder…** and reset. The driver prints the drive letter it was given. The folder is remembered for the next launch.

- Human68k names are 18 bytes plus a 3 byte extension. Longer names are cut, characters Shift-JIS does not have become `_`, and names that would then be the same get `@0`, `@1` and so on.
- Files whose names start with `.` and symbolic links are not shown, and nothing outside the folder can be reached.
- **HDD → Shared Folder → Allow Writing** lets Human68k create, overwrite, rename and delete files in the folder. It takes effect at once and is remembered; choosing a folder turns it off again. Deleted files do not go to the Trash.
- When Human68k changes a file whose name it sees shortened, the Mac file keeps its long name. Programs that save by deleting or renaming the original and writing a new file leave the short name.
- Holding CTRL while the driver loads selects its Windrv compatible mode, which works too.

### Screen Rotation (Tate Mode)

The X68000 emulator supports 90-degree screen rotation for vertical games, commonly known as "tate mode":

#### Supported Games
- **Dragon Spirit**: Classic vertical shooter requiring portrait orientation
- **Other Vertical Games**: Any X68000 game designed for vertical play

#### Usage
1. **Rotate Screen**: Use **Display → Rotate Screen** (⌘R) to toggle between orientations
2. **Direct Selection**: Choose **Display → Portrait Mode** for vertical games
3. **Window Adjustment**: macOS automatically resizes the window for optimal display
4. **Control Consistency**: Joycard controls remain unchanged regardless of rotation

#### Technical Features
- **Smooth Rotation**: SpriteKit-based rotation with proper aspect ratio maintenance
- **Persistent Settings**: Rotation preference is saved and restored between sessions
- **Optimal Scaling**: Automatic scaling ensures games fill the available screen space
- **No Performance Impact**: Rotation processing doesn't affect emulation performance

## Architecture

MPX68K uses a multi-layered architecture that bridges modern Swift UI frameworks with low-level C/C++ emulation code.

### Language Stack
- **Swift**: UI layer (AppKit menus, SpriteKit, SwiftUI panels), device management, file system, logging infrastructure
- **C**: Core emulation engine (CPU, hardware, memory management)
- **C++**: Sound generation (fmgen), the internal SC-55, emulation components
- **Bridging headers** expose the C APIs to Swift

### Key Components
- **GameScene.swift**: Main emulation viewport using SpriteKit
- **FileSystem.swift**: Secure file handling and disk image management  
- **X68Logger.swift**: Professional logging system with categorization
- **X68Security.swift**: Input validation and security functions
- **JoyController.swift**: GameController and generic USB HID joystick integration
- **X68JoyCard.swift**: Virtual joycard implementation
- **SCCManager.swift**: Serial (RS-232C) backend selection
- **MIDIController.swift** / **SC55/** / **SC55Native/**: External MIDI and the internal SC-55 module
- **CRT/** / **Superimpose/**: CRT display pipeline and background video
- **MonitorView.swift**: Machine Monitor window (macOS)
- **px68k/**: Complete X68000 hardware emulation in C/C++
- **c68k/**: C68K CPU emulator project (reference core, not linked into the app)

For detailed architecture documentation with diagrams, see [ARCHITECTURE.md](ARCHITECTURE.md).

## Recent Updates

### Version 5.0
- **New CPU Core**: The MC68000 is now emulated by [Musashi](https://github.com/kstenerud/Musashi) instead of C68K. Address errors now raise their exception, and instruction timing matches the SingleStepTests/680x0 vectors in far more cases. If software behaves differently from before, compare it with 4.10 (build 960), the last release with C68K
- **New Internal SC-55**: MPX68K's own sound engine replaces Nuked SC-55. It reads the instruments from your ROMs without running the firmware, and also supports SC-155 and SC-55mkII ROM sets
- **SC-55 Firmware 1.00 and 2.00 No Longer Supported**: The internal SC-55 needs an SC-55 v1.21, SC-155 or SC-55mkII ROM set and shows a message for any other
- **RS-232C TCP Server**: Accepts connections from this Mac only by default. **Allow external connections this time** opens it to other machines until the server stops
- **Third-Party Notices**: The license texts and notices of the bundled components are now included in the app
- **SC-155 ROM Folders (build 963)**: A folder with the original SC-155 ROM files next to `sc55_waverom1.bin` to `sc55_waverom3.bin` now loads. Earlier 5.0 builds reported that `sc55_rom1.bin` was missing
- **Recording (build 964)**: Recording continues when a program changes the screen resolution; the image scales to fill the original frame
- **Graphics (build 964)**: Corrected the graphics shown during GVRAM fast clear and fixed uneven dithering at the default window size
- **CPU and Sound (build 964)**: Optimized Musashi execution and RAM/IPL access, refined SC-55 note timing, and adjusted output rounding on the mk1
- **Recording (build 965)**: Optimized pixel conversion for fixed-resolution and scaled frames and added a writer-status guard before appending video frames
- **Shared Folder (build 966)**: A Mac folder can be used as a drive in Human68k through `WindrvXM.SYS` or its Windrv compatible mode. It is read-only unless you allow writing; see [Shared Folder](#shared-folder)
- **CPU Timing (build 967)**: Corrected register-to-register long operations (`ADD.L`, `SUB.L`, `AND.L`, `OR.L`, `ADDA.L`, `SUBA.L`) and `ADDQ.W #,An` to the MC68000's 8 clocks

### Version 4.10
- **Unified `XEIJROM.DAT` Support**: Automatically loads a 1MB XEiJ unified ROM image (`$F00000-$FFFFFF`) when placed alongside `IPLROM.DAT` (or standalone in the ROM folder), mapping CGROM, `$FC0000-$FDFFFF` extended ROM, and IPLROM, with automatic `$FC0000-$FC1FFF` `SCSIINROM` masking for SASI motherboard compatibility
- **SASI Multi-HDD (HD0–HD14)**: Mount, save, and eject independent `.hdf` images across SASI slots HD0–HD14 via **HDD → SASI Drives**, with per-slot persistence and duplicate-mount protection
- **SCSI Multi-Target (ID 0–6)**: Mount separate `.hds` data disks on SCSI IDs 1–6 alongside the ID 0 boot disk via **HDD → SCSI Devices**, exposed as additional block units with per-target persistence
- **DMAC Bus Error Reporting**: Report source and first-descriptor bus errors cleanly and fix `DMAERR` / `DMAINT` error-code selection
- **Illegal Instruction Exception (build 959)**: 68010+ opcodes that the c68k decoder had no case for (MOVEC, MOVE from CCR, BKPT and others) now take the illegal instruction exception instead of running as no-ops, so XEiJ IPLROM 1.6 detects an MC68000 and Human68k 3.02 boots from `XEIJROM.DAT`
- **Mouse Double-Click & Right-Click (`VS.X`)**: Shortened capture-mode button edge hold from 6 frames (~100 ms) to 2 frames (~33 ms) so clicks stay within IOCS `_MS_OFFTM` / `_MS_ONTM` timeouts, and made **Original Mouse SCC (Compat)** always reply to RTS rising edges so the IPLROM mouse receiver no longer stalls in timeout and drops clicks
- **ROM Setup (build 960)**: When `IPLROM.DAT` is missing, MPX68K offers to download Sharp's freely released X68000 EXPERT IPL-ROM 1.0, verifies the ROM and license text with SHA-256, and saves them only after you accept the license. Without `CGROM.DAT`, substitute glyphs can be generated from Mac fonts
- **Software Keyboard Redraws (build 960)**: A key or LED change now re-evaluates only the affected key caps instead of the whole keyboard

### Version 4.9
- **68000 Bus Error Precision**: Aborts every remaining bus cycle of a faulting instruction (sprite controller undecoded CRT modes and second MIDI board probe) so partial writes no longer leak to RAM or registers

### Version 4.8
- **FLOPPY Ukun**: Use real floppy drives through TNB製作所's FLOPPY Ukun (FUK.java from XEiJ+t, ported with permission)
- **68000 Accuracy**: Fixed CHK, NEGX.l, ROXR/ROXL.l, ASL.l by 32, UNLK A7 and DIVS/DIVU overflow, found with the SingleStepTests/680x0 vectors
- **Background Video Brightness**: High / Medium / Low
- **Function Keys**: Per-key defaults for keys never assigned; stored assignments are kept
- **Video & Devices**: Special-priority palette fixes, CRTC operation port, FDC READ ID, MFP RSR buffer-full, `SCSIEXROM.DAT` validated by its SCSIEX signature
- **Boot Prompt**: Closes once media is mounted from the menu, by drag and drop, or elsewhere

### Version 4.7
- **Main Memory Menu**: Main memory size shared with `SWITCH.X` instead of forcing 12 MB
- **Disk Loading**: Images open from any folder the sandbox allows, iCloud images are downloaded first, and failures are reported
- **ADPCM**: The decoder resets on PLAY while playing, and DC is removed from the mix
- **Video**: Special priority and translucency honour R2 bit 10 in every mode
- **RS-232C**: The RS-232C port is now SCC channel A, separate from the mouse channel. It has baud-rate timing, a receive FIFO, CTS/DSR/DCD, and interrupts. The PTY and TCP backends use it, and CTS/DSR/DCD follow the host connection
- **68000 Bus Error**: Unanswered bus accesses (e.g. the second MIDI board probe) raise a bus error, so EXACT's SMIDRV, and therefore Geograph Seal, starts
- **US Keyboard Layout & Key Remapping (F11–F20)**: ANSI symbol translation and layout-independent function-key assignment
- **Fix**: The XDF file handle is restored on the macOS path

### Version 4.6
- **Generic USB HID Joysticks**: Devices such as the X68000 Z JOYCARD work even though GameController doesn't surface them
- **Joycard Mode**: Now a checked menu item. In joycard mode, printable keys drive only the joycard
- **Fix**: Saved floppies are restored again under the App Sandbox

### Version 4.5
- **Accurate CPU Clock**: The CPU runs at its nominal clock (previously every setting ran about 5x fast). Added **Turbo 2x–5x** and **No-Wait**
- **FDD Write-Protect** per drive, and automatic read-only mounting of image files that can't be written
- **Guest Power-Off** screen, machine-class reporting at `$E8E00B`, and the correct ILLEGAL stacked PC (ported from MX68K)
- **SCSI Setup**: **Create Empty SCSI HDD…**, booting from floppy with a blank SCSI image, and external-board detection by `FORMAT.X` / `SWITCH.X` / `HDID.X`
- **Release**: `tools/release/make-dmg.sh` builds a drag-to-install DMG

### Version 4.4
- **Internal SC-55**: MIDI synthesis from your own SC-55 ROMs, with a saved volume setting and reduced timing jitter (see below)
- **Fixes**: Cancelling boot-media selection and loading feedback, the on-screen joycard A/B mapping, and the apostrophe/colon/semicolon keys
- Always-on trace logs disabled; unused swift-crypto package removed

### Version 4.3
- **`.2hd` floppy images**
- **CRTC Timing**: Per-field timing derived from the CRTC registers, raster copy during the horizontal front porch, and interlaced modes rendered with alternating fields
- **Screenshot & Recording**: PNG screenshots and `.mov` recording with sound
- **Machine Monitor**: Monitor window and UNIX-socket interface with FDD hot-swap
- **SCSI-U (すかじーUくん)** storage bus mode
- **JoyportU** command-mode read protocol
- ROM content validation with error dialogs; host-side core unit tests and GitHub Actions CI

### Version 4.2

#### New Features
- **SASI / SCSI Dual-Boot**: Switch the hard disk bus between SASI and SCSI at runtime. SCSI boot uses an IPL-ROM-first architecture with the external CZ-6BS1 ROM mapped at `$EA0000-$EA1FFF`
- **CRT Display Pipeline**: Full shader chain with scanlines, bloom, vignette, noise, curvature, chromatic aberration, and persistence — plus a dedicated SwiftUI settings panel (⌘,) and Off / Subtle / Standard / Enhanced presets
- **Background Video Superimpose**: Overlay a local video file as a luma-keyed background, with adjustable threshold / softness / intensity
- **Adjustable CPU Clock**: 1 / 10 / 16 / 24 / 40 / 50 MHz selection from the Clock menu
- **Serial Communication**: Mouse-only (default), PTY terminal access, TCP client, and TCP server backends
- **MIDI Output with Delay**: External MIDI or internal SC-55 output with configurable delay and buffering
- **JoyportU Support**: ATARI-style joystick integration with Notify / Command modes
- **Disk State Management**: Auto-mount modes (Disabled / Restore Last Session / Smart Load / Manual) with save/restore and session info
- **HDD Authoring**: Create empty `.hdf` images from the app, then format under Human68k with `FORMAT.X`
- **Additional Disk Formats**: Added `.d88` and `.hdm` floppy image support

#### Fixes & Improvements
- **Mouse Reliability**: Capture stability, Y-inversion fix, drift/inertia tuning, and SCC compatibility mode for VS.X double-click
- **Rendering**: Skip unchanged frames to reduce GPU load
- **Audio**: ADPCM / OPM ring-buffer mixing rework, ADPCM timing refinement
- **Build System**: macOS deployment target lowered to 12.0, x86_64 re-enabled for Intel Macs
- **Secure Restorable State**: Enabled on macOS
- **Compiler Warnings**: Legacy dead-code SCSI helpers removed, keeping the build warning-free

## Development

### Project Structure
```
MPX68K/
├── X68000 Shared/          # Shared Swift code and emulation core
│   ├── px68k/              # C/C++ emulation core
│   │   ├── x68k/           # X68000 hardware components
│   │   ├── fmgen/          # FM sound synthesis (C++)
│   │   ├── m68000/         # CPU wrapper
│   │   └── x11/            # Platform abstraction
│   ├── *.swift             # Swift UI and business logic
│   ├── X68Logger.swift     # Professional logging system
│   ├── X68Security.swift   # Security and validation
│   └── FileSystem.swift    # Secure file management
├── X68000 macOS/           # macOS-specific code
│   ├── AppDelegate.swift   # Menu integration
│   └── GameViewController.swift # Main view controller
├── c68k/                   # C68K reference core (not linked into the app)
│   └── c68k.xcodeproj      # Independent build system
├── tests/                  # Host-side unit tests (core, keyboard, SC-55)
├── tools/                  # Self-booting test disks and the DMG release script
├── CLAUDE.md               # Development guidelines
├── ARCHITECTURE.md         # Detailed architecture docs
├── LICENSE                 # License summary for all components
├── ATTRIBUTION.md          # Upstream project attribution
└── LICENSES/               # Full license texts (GPL-2.0, kero_src.txt, third-party notices)
```

### Building

#### Prerequisites
- Xcode 26 or later (the project uses Xcode project format 90)
- macOS 12.0 (Monterey) or later as the deployment target

#### Build Commands
```bash

# Clean build
xcodebuild -project X68000.xcodeproj -scheme "X68000 macOS" -configuration Debug clean build

# Release build
xcodebuild -project X68000.xcodeproj -scheme "X68000 macOS" -configuration Release build

# Archive for distribution
xcodebuild -project X68000.xcodeproj -scheme "X68000 macOS" -configuration Release archive

# Universal Release build packed into a drag-to-install DMG (+ zip and SHA256SUMS.txt)
tools/release/make-dmg.sh
```

#### Tests
```bash
# Emulation-core unit tests (any platform with a C compiler; CI runs them on Linux)
make -C tests/core
make -C tests/core musashi
```
CI (GitHub Actions) runs the core tests on Linux and builds the macOS app on every push and pull request.

#### CPU core comparison
[Migration notes and test commands](X68000%20Shared/px68k/m68000/musashi/MPX68K.md)

#### Code Quality
- **Zero Compiler Warnings**: Clean builds with no warnings
- **Memory Safety**: Comprehensive bounds checking 
- **Thread Safety**: Race condition prevention
- **Performance Profiling**: Built-in logging for performance monitoring

## Contributing

1. Fork the repository
2. Create a feature branch
3. Make your changes
4. Run `make -C tests/core` and build the macOS app
5. Submit a pull request

Please refer to `CLAUDE.md` for detailed development guidelines and architectural notes.

## License

See [LICENSE](LICENSE) for the license summary and [ATTRIBUTION.md](ATTRIBUTION.md) for full upstream attribution.

# Third-Party Notices

- **px68k** (hissorii/px68k) — upstream emulator core, derived from WinX68k by Kenjo (けろぴー). WinX68k terms: `LICENSES/kero_src.txt`.
- **[Musashi](https://github.com/kstenerud/Musashi)** — MC68000 CPU core by Karl Stenerud, MIT, modified for MPX68K. It includes **SoftFloat** 2b by John R. Hauser. Notices and license texts are in `LICENSES/THIRD_PARTY_NOTICES.txt`.
- **C68K** by Stephane Dallongeville — MC68000 CPU emulator, GPL-2.0-or-later (see `LICENSES/GPL-2.0.txt`). Used only as a reference core in the host tests; not included in the app since 5.0.
- **fmgen** — FM/PSG sound implementation. Copyright (C) cisc 1998, 2003. Modified for px68k / MPX68K; see the [original terms (Japanese, EUC-JP)](X68000%20Shared/px68k/fmgen/readme.txt) and the [list of changes](X68000%20Shared/px68k/fmgen/MODIFICATIONS.md).
- **FUK.java** from XEiJ+t by TNB製作所 — FLOPPY Ukun support, ported to C (`X68000 Shared/px68k/x68k/fuk.c`) with the author's permission.
- **[PiSCSI](https://github.com/PiSCSI/piscsi)** — The shared folder device follows the behaviour of its Human68k host file system. BSD 3-Clause; the notice is in `LICENSES/THIRD_PARTY_NOTICES.txt`.
- **d68k**, **BSD host and file I/O code**, and **AnalogJoystick** — notices and license texts are in `LICENSES/THIRD_PARTY_NOTICES.txt`.

This product includes software developed by NONAKA Kimihiro.
This product includes software developed by TooLs GmbH.

No SHARP ROMs are bundled. See [ROM Files Setup](#rom-files-setup) for download and import options.

## Acknowledgments

- **px68k**: Original X68000 emulator core
- **Musashi**: MC68000
- **fmgen**: FM sound synthesis library
- **TNB製作所 (たんぼ)**: For FLOPPY Ukun, for permission to port FUK.java from XEiJ+t, and for explaining how the unit is meant to be driven
- **Sharp**: Original X68000 computer system
- This product includes software developed by NONAKA Kimihiro.
- This product includes software developed by TooLs GmbH.

## Links

- [GitHub Repository](https://github.com/YosAwed/MPX68K)
- [Issues & Bug Reports](https://github.com/YosAwed/MPX68K/issues)

---

*SHARP X68000 is a trademark of SHARP CORPORATION. This project is not affiliated with SHARP CORPORATION.*
