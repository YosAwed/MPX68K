# fmgen: changes from the original

fmgen is an FM sound generator by cisc.
Copyright (C) cisc 1998, 2003. The original terms (in Japanese, EUC-JP) are in
[readme.txt](readme.txt). They require that text to be shipped **unmodified**
with the source code, and changes to the source code to be stated. This file
states the changes; do not edit `readme.txt` (its encoding included).

Base version: fmgen 008 (2003-09-02), as bundled with px68k.

## Changes made in px68k, before the code was imported here

Identified from the code, not from a diff against cisc's release, so this
list may be incomplete.

- `opm.h`, `opm.cpp`: `OPM::Mix` takes an output rate and the bounds of a ring
  buffer (`rate`, `pbsp`, `pbep`), wraps at the end of the buffer, and repeats
  samples for 11025 Hz and 22050 Hz.
- `fmg_wrap.cpp`, `fmg_wrap.h`: C interface to the emulator (not part of fmgen).

## Changes made in MPX68K (since the import on 2020-03-28)

- 2020-03-30: Removed `opna.cpp`, `opna.h`, `psg.cpp`, `psg.h`, `file.cpp` and
  `file.h` (only the OPM is used), and the `psg.h` include in `opm.h`.
- 2025-07-12, `opm.cpp`: `OPM::Mix` clears all four mixing buffers for each
  sample, and writes silence when no channel is active.
- 2025-08-05, `fmgen.cpp`, `fmgeninl.h`: Split comma expressions into
  statements and added parentheses to silence compiler warnings. No change in
  behaviour.
- 2025-08-22: Added `fmgen_config.h`, `fmgen_simd.h`, `fmgen_optimized.cpp`,
  `opm_optimized.cpp`, `opm_optimized_safe.cpp` and `OPTIMIZATION_NOTES.md`.
  These are experiments and are not compiled into the app.
- 2026-12-07, `fmg_wrap.cpp`, `fmg_wrap.h`: Report the time to the next timer
  overflow, so that timer interrupts are raised on time.
- 2026-12-22, `fmgen.cpp`, `fmgeninl.h`, `opm.cpp`: Restored the Japanese
  comments, damaged by an earlier edit, and converted them from EUC-JP to
  UTF-8. Added a notice of modification to these files and `opm.h`.
  Restored `readme.txt`, which had been removed on 2020-03-29.

`fmgen.h`, `fmgen_types.h`, `fmtimer.cpp`, `fmtimer.h`, `misc.h`, `headers.h`
and `diag.h` have not been changed since the import.

When you change a file in this directory, add an entry here.
