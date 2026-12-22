# fmgen modifications in MPX68K

The unmodified upstream license text is in `readme.txt` (EUC-JP), copied from
px68k's `fmgen/readme.txt`. Do not edit that file.

This note records changes relative to cisc's fmgen and to the copy shipped
with hissorii/px68k.

## Changes already present in px68k

px68k's README records these changes from cisc's original:

- `FM_SAMPLETYPE` changed from `int32` to `int16` (`fmgen.h`)
- Mix path added to duplicate samples for 11 kHz, 22 kHz and 44 kHz output

px68k also adapted includes to its own tree (`common.h`, `headers.h`,
`fmgen_types.h`) and added the host glue in `fmg_wrap.cpp` / `fmg_wrap.h`.

## Changes in MPX68K relative to hissorii/px68k

- `fmgen.cpp`, `fmgeninl.h`, `opm.cpp`: Japanese comments converted from
  EUC-JP to UTF-8. Some comma assignments were split into separate
  statements. In `Channel::GetLFOMode`, the LFO AM mask expression is
  parenthesized. In `OPM::Mix`, `ibuf[0]` is cleared with the other mix
  buffers, and Mix writes silence when no channels are active.
- `opm.h`: unused `#include "psg.h"` removed.
- `fmg_wrap.cpp`, `fmg_wrap.h`: Mercury / YMF288, Juliet / ROMEO, and the
  related register log removed. `OPM_TimerNextEvent` added. Optional MIDI
  output code is present but compiled out (`FM_MIDI_OUT` is 0).
- Added, and not compiled by the Xcode target: `fmgen_config.h`,
  `fmgen_simd.h`, `fmgen_optimized.cpp`, `opm_optimized.cpp`,
  `opm_optimized_safe.cpp`, `OPTIMIZATION_NOTES.md`.

## Dates of the changes in MPX68K

- 2020-03-30: `opna.cpp`, `opna.h`, `psg.cpp`, `psg.h`, `file.cpp`, `file.h`
  and the `psg.h` include removed; only the OPM is used.
- 2025-07-12: `OPM::Mix` buffer clearing and silence output (`opm.cpp`).
- 2025-08-05: statement splitting and parentheses (`fmgen.cpp`,
  `fmgeninl.h`). No change in behaviour.
- 2025-08-22: experimental optimized files added; not compiled into the app.
- 2026-12-07: `OPM_TimerNextEvent` added (`fmg_wrap.cpp`, `fmg_wrap.h`).
- 2026-12-22: Japanese comments damaged by an earlier edit restored and
  converted to UTF-8 (`fmgen.cpp`, `fmgeninl.h`, `opm.cpp`). Notices of
  modification added to these files and `opm.h`. `readme.txt`, removed on
  2020-03-29, restored.

When you change a file in this directory, add an entry here.
