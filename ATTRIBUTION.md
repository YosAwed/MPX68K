# Attribution

MPX68K builds on the work of many authors. This file records the
provenance of the third-party code vendored in this repository.

## px68k / WinX68k (Keropi)

- **Location**: `X68000 Shared/px68k/` (hardware emulation: FDC, SASI/SCSI,
  CRTC, ADPCM, MFP, etc.)
- **Upstream**: <https://github.com/hissorii/px68k>
- **Author**: hissorii, based on WinX68k by Kenjo (けろぴー)
- **Lineage**: px68k is a portable port of **WinX68k (WinX68k高速版 /
  "Keropi")** by Kenjo (けろぴー). The Japanese comments throughout the
  hardware emulation sources originate from WinX68k.
- **License**: WinX68k source terms as published by Kenjo. The unmodified
  document is `LICENSES/kero_src.txt` (Shift-JIS), copied from px68k's
  `doc/kero_src.txt`. The same file is also at
  `X68000 Shared/px68k/doc/kero_src.txt`.
- **Notes**: The WinX68k MPU core and `WINDRV.C` are listed in that
  document as requiring separate permission; neither is included in
  MPX68K.

## Musashi — MC68000 CPU core

- **Location**: `X68000 Shared/px68k/m68000/musashi/`; the interface to the
  emulator is `X68000 Shared/px68k/m68000/musashi_adapter.c`
- **Upstream**: <https://github.com/kstenerud/Musashi>
- **Revision**: `313ebf1bd9f4d0d93341eb5ce21fd8a119e9dbdd`
- **Author**: Copyright Karl Stenerud. FPU code by R. Belmont.
- **License**: MIT. The text is in the source headers and `readme.txt`, and
  is reproduced in `LICENSES/THIRD_PARTY_NOTICES.txt`.
- **Not included**: upstream's `m68kmmu.h` (PMMU emulation). It carries a
  separate MAME Team copyright without license terms, and an MC68000 has no
  PMMU.
- **Modifications**: `m68k_in.c`, `m68kconf.h`, `m68kcpu.c` and `m68kcpu.h`
  are changed from that revision. `mpx68000_fault.h` and `mpx68000_ops.h` are
  MPX68K's additions. `m68kops.c` and `m68kops.h` are generated from
  `m68k_in.c`. See `MPX68K.md` in the same directory.

## SoftFloat — floating-point routines used by Musashi

- **Location**: `X68000 Shared/px68k/m68000/musashi/softfloat/`
- **Author**: John R. Hauser, Release 2b
- **Provenance**: A derivative repackaged by MAME and distributed with
  Musashi. The files are identical to those in the Musashi revision above.
- **License**: SoftFloat 2b terms, reproduced in
  `LICENSES/THIRD_PARTY_NOTICES.txt`. They restrict use to those who take
  responsibility for losses and indemnify John Hauser and the International
  Computer Science Institute.

## C68K — M68000 CPU emulator

- **Location**: `X68000 Shared/px68k/m68000/c68k/` (also built as a
  static library via `c68k/c68k.xcodeproj`)
- **Use**: Reference core for the host tests. The application has not
  included it since version 5.0, when Musashi replaced it.
- **Author**: Copyright 2003–2004 Stephane Dallongeville
- **License**: GNU General Public License, version 2 or later. The license
  notice in the source files states the files are part of **Yabause**, the
  Sega Saturn emulator through which this copy of C68K was distributed.
  Full license text: `LICENSES/GPL-2.0.txt`.

## Debabelizer — M680x0 disassembler (d68k)

- **Location**: `X68000 Shared/px68k/x68k/d68k.c`, `d68k.h`
- **Author**: Copyright 1999 Karl Stenerud
- **License**: Freeware. The license header states the code "may be freely
  used as long as this copyright notice remains unaltered in the source code
  and any binary files containing this code in compiled form."
- **Notice**: The same text is reproduced in `LICENSES/THIRD_PARTY_NOTICES.txt`.

## fmgen — FM Sound Generator

- **Location**: `X68000 Shared/px68k/fmgen/`
- **Author**: Copyright (C) cisc 1998, 2003
- **License**: cisc's distribution terms. The unmodified text is
  `X68000 Shared/px68k/fmgen/readme.txt` (EUC-JP), copied from px68k's
  `fmgen/readme.txt`. Do not edit that file.
- **Modifications**: Listed in `X68000 Shared/px68k/fmgen/MODIFICATIONS.md`.
- **Notes**: FM synthesis core used for OPM (YM2151) emulation. The source
  headers credit Tatsuyuki Satoh (fm.c for M.A.M.E.), Hiromitsu Shioya
  (ADPCM-A), DMP-SOFT (OPNB), and KAJA (test program).
- **Terms in short**: state the origin (author and copyright), distribute
  only as free software, state any changes to the source, and ship the readme
  unmodified with the source. Building it into commercial software, shareware
  included, needs cisc's prior consent.

## win32api compatibility layer / dosio

- **Location**: `X68000 Shared/px68k/win32api/`
- **Author**: Copyright (c) 2003 NONAKA Kimihiro (file I/O layer originating
  from NP2/xkeropi). `peace.c` is Copyright 2000 Masaru OKI. `dosio.c` also
  contains MS-DOS conversion code from Wolfgang Solfrank / TooLs GmbH
  (1995, 1997) and Paul Popelka (1992).
- **License**: BSD-style licenses, including advertising clauses for
  NONAKA Kimihiro and TooLs GmbH. Full texts are in
  `LICENSES/THIRD_PARTY_NOTICES.txt`.
- **Advertising**: Materials that mention features or use of this software
  must display "This product includes software developed by NONAKA Kimihiro."
  and "This product includes software developed by TooLs GmbH."

## px68k host files

- **Location**: `X68000 Shared/px68k/x11/keyboard.c`, `mouse.c`,
  `windraw.c`, `dswin.c`, `prop.c`
- **Author**: NONAKA Kimihiro (2003, 2008)
- **License**: 2-clause BSD. Full texts are in
  `LICENSES/THIRD_PARTY_NOTICES.txt`.

## AnalogJoystick

- **Location**: `X68000 Shared/TAAnalogJoyStick.swift`
- **Upstream**: <https://github.com/MitrofD/AnalogJoystick>
- **Author**: Dmitriy Mitrophanskiy
- **License**: MIT. Full text is in `LICENSES/THIRD_PARTY_NOTICES.txt`.

## Windrv / WindrvXM shared folder device

- **Location**: `X68000 Shared/px68k/x68k/windrv.c`, `windrv_fs.c`
- **Author**: Written for MPX68K. WinX68k's `WINDRV.C` was not used.
- **Protocol**: The ports are those used by `WindrvXM.SYS` 0.27 by co, whose
  documentation declares it CC0. The driver itself is not distributed with
  MPX68K.
- **Behaviour followed**: `cfilesystem.cpp` of PiSCSI
  (<https://github.com/PiSCSI/piscsi>, revision
  `4f800bae944bbcbc185b47b7ac28ccaf7c94906c`), for drive parameters, answers
  to IOCTRL and drive control, and the `@` suffix of colliding names.
  Copyright PI., GIMONS, akuker and PiSCSI contributors, BSD 3-Clause. The
  notice is reproduced in `LICENSES/THIRD_PARTY_NOTICES.txt`.

## FUK.java (XEiJ+t) — FLOPPY Ukun support

- **Location**: `X68000 Shared/px68k/x68k/fuk.c` (C port of the protocol
  and state machine); `fuk_host.c` and `fuk.h` are MPX68K's own code
- **Original**: `FUK.java` in XEiJ+t, Copyright (C) 2025-2026 TNB製作所
- **Permission**: Ported to C for MPX68K with the permission of TNB製作所
  (2026-11).
- **Notes**: FLOPPY Ukun (ふろっぴU君) is TNB製作所's USB unit that drives
  real X68000 5-inch floppy drives. The port keeps FUK.java's status
  prediction and caching; the deviations are noted in the source comments.

## MPX68K application layer

- **Location**: `X68000 Shared/*.swift`, `X68000 macOS/`
- **Authors**: GOROman (original iOS port of px68k), YosAwed (macOS port
  and ongoing development), and contributors.
- **Upstream**: <https://github.com/YosAwed/MPX68K>

## Internal SC-55 sound module

- **Location**: `X68000 Shared/SC55Native/`, `X68000 Shared/SC55/`
- **Authors**: MPX68K's own code. It replaced Nuked SC-55, which earlier
  versions included; none of that code remains.
- **Acknowledgements**: The order of the address lines of the wave ROMs was
  discovered by NewRisingSun and, with that of the data lines, published in
  <https://github.com/Kitrinx/SC55_Soundfont> by Kitrinx and NewRisingSun. The
  layout of the control and CPU ROMs is described by the EmuSC project
  (<https://github.com/skjelten/emusc>). Nuked SC-55 by nukeykt and
  contributors (<https://github.com/nukeykt/Nuked-SC55>) served as the
  reference for listening tests and measurements.
- No Roland firmware, wave ROMs or artwork are included.
