// ---------------------------------------------------------------------------------------
//  CRTC_TIMING.H - Pure CRTC timing model (no side effects)
// ---------------------------------------------------------------------------------------
//
// Derives the scan geometry and clock timing that the real CRTC would
// produce from the raw register file (CRTC_Regs layout: register N is
// stored big-endian at bytes [2N]=high, [2N+1]=low) plus the HRL bit of
// system port $E8E007.
//
// This model has no side effects and touches no emulator globals, so it can
// be computed speculatively (pending timing), compared against the legacy
// fixed-frame values (VSYNC_HIGH / VSYNC_NORM split by VLINE_TOTAL), shown
// in a debug monitor, and unit-tested on the host.
//
// It is the shared timing/scan decoder used by the CRTC rework:
//   raw registers -> pending timing -> active timing snapshot -> scheduler.

#ifndef PX68K_CRTC_TIMING_H
#define PX68K_CRTC_TIMING_H

#include "common.h"

// Oscillators on the X68000 mainboard (Hz).
// The dot clock is one of these divided by a small ratio selected by
// R20 bit4 (HF), R20 bits1-0 (HRES) and the HRL bit ($E8E007 bit1).
// Frequencies and the selection table follow XEiJ's CRTC analysis
// (https://stdkmd.net/xeij/, CRT_DEFAULT_FREQS = {38863632, 69551900,
// 50349800}), independently re-implemented here.
#define CRTC_OSC_15K_HZ     38863632UL  // 15.98kHz-group modes
#define CRTC_OSC_31K_HZ     69551900UL  // 31.5kHz-group modes
#define CRTC_OSC_VGA_HZ     50349800UL  // VGA-timing modes (later models)

// Scan structure, decided by HF (R20 bit4) and VRES (R20 bits3-2):
//   HF=1, VRES=1 -> NORMAL      one raster per display line
//   HF=1, VRES=0 -> DOUBLE      raster duplication: each display line is
//                               scanned twice (512 rasters show 256 lines)
//   HF=0, VRES=0 -> SLIT        15kHz 256-line scan; on the CRT each raster
//                               leaves an unlit slit line below it
//   VRES > HF    -> INTERLACE   two alternating fields per frame
// DOUBLE_EXCEPT_SP is the hardware quirk where raster duplication applies
// to text/graphics but the sprite unit keeps 512-line addressing. Deciding
// it needs sprite-controller state, which this register-only model does not
// see: the model reports DOUBLE, and a caller that knows the sprite setup
// may refine it. (XEiJ: crtNormal / crtSlit / crtDuplication /
// crtDupExceptSp / crtInterlace.)
typedef enum {
    CRTC_SCAN_NORMAL = 0,
    CRTC_SCAN_SLIT,
    CRTC_SCAN_DOUBLE,
    CRTC_SCAN_DOUBLE_EXCEPT_SP,
    CRTC_SCAN_INTERLACE
} CrtcScanMode;

typedef struct {
    int line;       // destination and VRAM data row in the woven buffer
    int draw;       // nonzero when this physical raster produces a row
} CrtcRasterMap;

// Decode the scan structure directly from R20.
CrtcScanMode CrtcTiming_DecodeScanMode(BYTE r20);

// Whether the sprite controller answers an access to addr ($EBxxxx) with R20
// (low byte) as it is. When R20 bits 4-0 are %1??1? (HF=1 and HRES bit1 set:
// 768x512, 1024x848, 640x480 and the like) the sprite registers
// ($EB0000-$EB07FF) and the PCG/BG area ($EB8000-$EBFFFF) are not decoded,
// and the access is a bus error. IOCS only treats %10110 (modes 16/17) as
// "no sprites", so _SP_INIT in mode 18 or 19 runs into this on real
// hardware (STUDIO KAMADA, X68000 bugs, ROM #19). The BG control registers
// at $EB0800 are outside the ranges that note names and stay decoded.
int CrtcTiming_SpriteAreaDecoded(BYTE r20, DWORD addr);

// Map one physical display raster to the row rendered for this field.
// Interlace updates one parity of a persistent woven buffer per field.
void CrtcTiming_MapRaster(CrtcScanMode mode, int raster_offset,
                          int field_parity, CrtcRasterMap *out);

typedef struct {
    // Horizontal geometry, in character columns (1 column = 8 dots).
    // The displayed columns are [h_disp_start, h_disp_end).
    int h_total;        // columns per raster incl. blanking: R00 + 1
    int h_sync_end;     // end of horizontal sync pulse:      R01 + 1
    int h_disp_start;   // first displayed column:            R02
    int h_disp_end;     // one past last displayed column:    R03

    // Vertical geometry, in rasters. Note the hardware convention differs
    // from horizontal: R06 is the last back-porch raster, so the displayed
    // rasters are [v_disp_first, v_disp_end] == [R06+1, R07] inclusive.
    // v_disp_start keeps the raw R06 value because the legacy emulator
    // (CRTC_VSTART and the vline loop in winx68k.cpp) treats [R06, R07) as
    // the display window -- one raster early. Schedulers must use
    // v_disp_first/v_disp_end, not the legacy window.
    int v_total;        // rasters per field incl. blanking:  R04 + 1
    int v_sync_end;     // end of vertical sync pulse:        R05 + 1
    int v_disp_start;   // raw R06 (legacy display-window start)
    int v_disp_first;   // first displayed raster:            R06 + 1
    int v_disp_end;     // last displayed raster:             R07

    // Mode bits
    int hf;             // R20 bit4:    0 = 15.98kHz group, 1 = 31.5kHz group
    int hres;           // R20 bits1-0: horizontal resolution select
    int vres;           // R20 bits3-2: vertical resolution select
    int hrl;            // $E8E007 bit1
    CrtcScanMode scan_mode;

    // Renderer mapping step: 1 = double-read, 2 = normal/slit,
    // 4 = interlace. This mirrors scan_mode.
    int v_step;

    // Dot clock as an exact rational: osc_hz / clock_div
    DWORD osc_hz;
    int clock_div;

    // Logical display size in dots (what the renderer must produce).
    // height follows the hardware scan structure: raster count halved for
    // DOUBLE, doubled for INTERLACE, unchanged for NORMAL/SLIT.
    int width;
    int height;

    // Convenience frequencies for monitors and tests. v_freq_hz is the
    // field rate (equal to the frame rate except in interlaced modes).
    // The scheduler must use the exact rationals, not these doubles.
    double dot_clock_hz;
    double h_freq_hz;
    double v_freq_hz;

    // Nonzero when the register combination describes a scannable frame:
    //   - displayed width is 1..128 columns and fits inside h_total
    //   - the vertical registers keep XEiJ's strict ordering
    //     R05 < R06 < R07 < R04 (sync + back porch end before the
    //     display, non-empty display window, front porch remains)
    // When zero, the CRTC should stop scanning; the CPU keeps running.
    int valid;
} CrtcTiming;

// Active field clock used by the execution scheduler. A guest programs the
// CRTC one byte at a time, so the raw register set can be transiently invalid.
// In that interval the hardware keeps running from the last complete setup;
// this state preserves its exact cycle fraction and nonzero raster count.
typedef struct {
    unsigned long long numerator;
    unsigned long long denominator;
    unsigned long long remainder;
    int vline_total;
} CrtcFieldClock;

// Compute the timing implied by a 48-byte CRTC register file and the HRL
// bit. Pure function: never reads or writes emulator state.
void CrtcTiming_FromRegs(const BYTE regs[48], int hrl, CrtcTiming *out);

// CPU cycles per raster / per field for a cpu_hz-clocked CPU, as an exact
// reduced fraction num/den. Accumulating num and carrying at den avoids
// long-run clock drift; callers wanting a plain number can divide.
void CrtcTiming_CyclesPerRaster(const CrtcTiming *t, DWORD cpu_hz,
    unsigned long long *num, unsigned long long *den);
void CrtcTiming_CyclesPerField(const CrtcTiming *t, DWORD cpu_hz,
    unsigned long long *num, unsigned long long *den);

void CrtcFieldClock_Init(CrtcFieldClock *clock, int fallback_cycles,
    int fallback_vline_total);
int CrtcFieldClock_Next(CrtcFieldClock *clock, const CrtcTiming *timing,
    DWORD cpu_hz, int current_vline_total, int *active_vline_total);

#endif
