/* Execute the FASTCLR.XDF first sector on MPX68K's Musashi and video core.
 * A small test bus supplies reset vectors, VDISP and a blank font. There is
 * no IPL ROM, FDC timing, keyboard, or host frame pacing in this test.
 */
#include <stdio.h>
#include <stdlib.h>
#include "common.h"
#include "winx68k.h"
#include "windraw.h"
#include "scrbuf.h"
#include "crtc.h"
#include "tvram.h"
#include "gvram.h"
#include "palette.h"
#include "x68kmemory.h"
#include "../m68000/m68000.h"
#include "musashi/m68k.h"
#include "fdd.h"
#include "disk_xdf.h"

void test_end_field(void);
static BYTE ram[0x20000];

int my_irqh_callback(int level) {
    (void)level;
    return M68K_INT_ACK_AUTOVECTOR;
}

static void unexpected(DWORD a) {
    fprintf(stderr, "Unexpected address $%06x at PC $%06x\n", a, m68000_get_reg(M68K_PC));
    exit(2);
}

BYTE cpu_readmem24(DWORD a) {
    if (a < sizeof(ram)) return ram[a];
    if (a >= 0xc00000 && a < 0xe00000) return GVRAM_Read(a);
    if (a >= 0xe00000 && a < 0xe80000) return TVRAM_Read(a);
    if (a >= 0xe80000 && a < 0xe80800) return CRTC_Read(a);
    if (a >= 0xe82000 && a < 0xe82400) return Pal_Read(a);
    if (a >= 0xe82400 && a < 0xe82800) return VCtrl_Read(a);
    if (a == 0xe88001)
        return (vline >= CRTC_VSTART && vline < CRTC_VEND) ? 0x13 : 0x03;
    if (a >= 0xf3a800 && a < 0xf3b800) return 0;
    unexpected(a);
    return 0;
}

WORD cpu_readmem24_word(DWORD a) {
    WORD high = cpu_readmem24(a);
    return (high << 8) | cpu_readmem24(a + 1);
}

static void write_byte(DWORD a, BYTE v) {
    if (a < sizeof(ram)) ram[a] = v;
    else if (a >= 0xc00000 && a < 0xe00000) GVRAM_Write(a, v);
    else if (a >= 0xe00000 && a < 0xe80000) TVRAM_Write(a, v);
    else if (a >= 0xe80000 && a < 0xe80800) CRTC_Write(a, v);
    else if (a >= 0xe82000 && a < 0xe82400) Pal_Write(a, v);
    else if (a >= 0xe82400 && a < 0xe82800) VCtrl_Write(a, v);
    else unexpected(a);
}

void cpu_writemem24(DWORD a, BYTE v) {
    MemByteAccess = 1;
    write_byte(a, v);
    MemByteAccess = 0;
}

void cpu_writemem24_word(DWORD a, WORD v) {
    write_byte(a, v >> 8);
    write_byte(a + 1, (BYTE)v);
}

static void draw_field(void) {
    static int overrun;
    CRTC_BeginField();
    for (vline = 0; vline < 568; ++vline) {
        CrtcScanMode mode = CRTC_LatchScanState();
        int cycles = 317 + (vline & 1);  /* approximately 10 MHz */
        overrun += m68000_execute(cycles - overrun) - cycles;
        DWORD pc = m68000_get_reg(M68K_PC);
        if (pc < 0x2000 || pc >= 0x2400) unexpected(pc);
        if (vline >= CRTC_VSTART && vline < CRTC_VEND) {
            CrtcRasterMap map;
            CrtcTiming_MapRaster(mode, vline - CRTC_VSTART, CRTC_FieldParity, &map);
            if (map.draw) {
                VLINE = map.line;
                WinDraw_DrawLine();
            }
        }
        CRTC_HorizontalFrontPorch();
    }
}

static int check_panel(int mode, int busy) {
    int errors = 0;
    for (int y = 96; y < 160; ++y) {
        for (int x = 64; x < 192; ++x) {
            WORD color = 0xd1ba;  /* cyan */
            if (busy) {
                int gold = mode == 0 || (((x / 8) ^ (y / 8)) & 1);
                color = gold ? 0xbfc6 : 0x6bc2;
            }
            errors += ScrBuf[y * SCRBUF_STRIDE + x] != Pal16[color];
        }
    }
    return errors;
}

static int run(void) {
    const BYTE masks[] = {2, 12, 3};
    int pulses = 0, previous = 0, pending = 0, errors = 0;
    for (int field = 0; field < 950; ++field) {
        draw_field();
        const int active = CRTC_FastClr != 0;
        const int request = (CRTC_Mode & 2) && !active;
        if (request || active || previous) {
            const int mode = ((pulses - previous) / 6) % 3;
            if (CRTC_Regs[43] != masks[mode]) {
                fprintf(stderr, "Unexpected R21 or phase at field %d\n", field);
                return 1;
            }
            int bad = check_panel(mode, active);
            errors += bad;
            if (active) {
                if (!pending || previous) return 1;
                ++pulses;
                errors += GVRAM_Read(0xc20101 + (mode == 2 ? 0x80000 : 0)) != 1;
                errors += GVRAM_Read(0xc3fdff + (mode == 2 ? 0 : 0x80000)) != 0;
                printf("%c %2d  field %3d  %d incorrect pixels\n",
                       'A' + mode, pulses, field, bad);
            } else if (previous) {
                /* The boot code adds one bar only after the VRAM checks. */
                for (int i = 0; i < 6; ++i) {
                    int mark = TVRAM_Read(0xe20000 + 230 * 128 + 10 + 3 * i);
                    errors += mark != (i <= (pulses - 1) % 6 ? 255 : 0);
                }
                if (pulses == 19) {  /* A, B, C and the start of the next A */
                    printf("19 pulses, %d pixel or memory errors\n", errors);
                    return errors != 0;
                }
            }
        }
        previous = active;
        pending = request;
        test_end_field();
    }
    fprintf(stderr, "Timed out after %d pulses\n", pulses);
    return 1;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "Usage: %s FASTCLR.XDF\n", argv[0]);
        return 2;
    }
    FDCID id = {0, 0, 1, 3};
    XDF_Init();
    if (!XDF_SetFD(0, argv[1]) || !XDF_Read(0, &id, ram + 0x2000)) {
        fprintf(stderr, "Cannot read boot sector from %s\n", argv[1]);
        XDF_Cleanup();
        return 2;
    }
    XDF_Cleanup();
    if (!WinDraw_Init()) return 2;
    CRTC_Init();
    TVRAM_Init();
    GVRAM_Init();
    Pal_Init();
    Scrbuf_Clear();
    ram[1] = 1;
    ram[2] = 0xf0;  /* initial supervisor stack = $01f000 */
    ram[6] = 0x20;  /* initial PC = $002000 */
    m68000_init();
    m68000_reset();
    int result = run();
    m68000_exit();
    WinDraw_Cleanup();
    return result;
}
