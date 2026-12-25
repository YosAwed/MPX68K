/* Monitor a static visible page while the CRTC clears a different page.
 * These are line-level video tests. No IPL, game, or host window required.
 * XEiJ 0.26.12.24 TEST, misc/cleartest2.s uses non-black graphics code 0.
 * The two 256-colour cases leave the palette untouched across both edges.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "common.h"
#include "winx68k.h"
#include "windraw.h"
#include "scrbuf.h"
#include "crtc.h"
#include "tvram.h"
#include "gvram.h"
#include "palette.h"
#include "bg.h"

void test_end_field(void);

static int errors;
static void check(int ok, const char *label) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", label);
    errors += !ok;
}
static void word(void (*write_byte)(DWORD, BYTE), DWORD a, WORD v) {
    write_byte(a, (BYTE)(v >> 8));
    write_byte(a + 1, (BYTE)v);
}
static void sample(const char *phase, DWORD front, DWORD back,
                   int busy, int back_code, WORD expected, int x, int y) {
    const int b = (CRTC_Read(0xe80481) & 2) != 0;
    const int f = GVRAM_Read(front), r = GVRAM_Read(back);
    const int dirty = TextDirtyLine[y];
    VLINE = y;
    WinDraw_DrawLine();
    const WORD actual = ScrBuf[y * SCRBUF_STRIDE + x];
    int ok = b == busy && f == 1 && r == back_code && actual == expected;
    printf("%s: %-10s  %d      %02x    %02x     %d      %04x    %04x\n",
           ok ? "PASS" : "FAIL", phase, b, f, r, dirty, actual, expected);
    errors += !ok;
}

static void probe(int indexed8, int front_page) {
    const int n = indexed8 ? 256 : 512;
    const int x = n / 2, y = n / 2;
    const int r21 = indexed8 ? (front_page ? 0x03 : 0x0c) : 0x02;
    const DWORD pixel = 0xc00001u + 2 * (512 * y + x);
    const DWORD front = pixel + 0x80000u * front_page;
    const DWORD back = pixel + 0x80000u * (1 - front_page);
    const int other = indexed8 ? 255 : 15;

    CRTC_Init(); TVRAM_Init(); GVRAM_Init(); Pal_Init(); Scrbuf_Clear();
    /* Fixed 31 kHz examples. Set dimensions explicitly; no CPU or video clocks. */
    word(CRTC_Write, 0xe80028, indexed8 ? 0x0110 : 0x0015);
    TextDotX = TextDotY = n;
    CRTC_LatchScanState();
    word(VCtrl_Write, 0xe82400, indexed8 ? 1 : 0);
    word(VCtrl_Write, 0xe82500, indexed8 ? 0x09e4 : 0x12e4);
    word(VCtrl_Write, 0xe82600, indexed8 ? (front_page ? 0x6c : 0x63) : 0x21);
    word(Pal_Write, 0xe82002, 0x4210);       /* visible graphics, code 1 */
    word(Pal_Write, 0xe82204, 0x07c0);       /* distinct background */
    if (indexed8) TextDrawWork[1024 * y + x] = 2;
    GVRAM_Write(front, 1); GVRAM_Write(back, other);
    const WORD base = GrphPal[1];
    const WORD expected_busy = indexed8 ? TextPal[2] : Pal16[0x8420];
    if (base == 0 || base == expected_busy || !expected_busy) exit(2);

    printf("\n%dx%d / %d colours    display P%d, clear P%d    R21=$%04x\n",
           n, n, indexed8 ? 256 : 16, front_page, 1 - front_page, r21);
    puts("      phase       busy   front back   dirty  RGB565  wanted");
    sample("idle", front, back, 0, other, base, x, y);
    word(CRTC_Write, 0xe8002a, r21);
    word(CRTC_Write, 0xe80480, 2);
    TVRAM_SetAllDirty(); /* exercise a pending request even on a cached line */
    sample("pending", front, back, 0, other, base, x, y);
    test_end_field();
    if (!indexed8) word(Pal_Write, 0xe82000, 0x8420);
    sample("active", front, back, 1, 0, expected_busy, x, y);
    test_end_field();
    if (!indexed8) word(Pal_Write, 0xe82000, 0);
    /* No explicit dirty flag here. A static front page must recover too. */
    sample("restored", front, back, 0, 0, base, x, y);
}

/* Compare each display mode against its own normal rendering of zero VRAM.
 * Seed all three line buffers so that stale priority/half-tone flags show up.
 * A nonzero palette[0] makes disabling all graphics an invalid shortcut. */
static void zero_code(int mode, int enables, int effects, int buffered) {
    const int width = 128;
    WORD expected[128];
    char name[120];

    CRTC_Init();
    TVRAM_Init();
    Pal_Init();
    GVRAM_Init();
    TextDotX = width;
    TextDotY = 256;
    VLINE = 0;
    Grp_DoubleBuffer = buffered;
    BG_Regs[8] = buffered ? 2 : 0;  /* exercise the normal buffer swap */
    word(VCtrl_Write, 0xe82400, mode);
    word(VCtrl_Write, 0xe82500, 0x12e4);
    word(VCtrl_Write, 0xe82600, 0x20 | enables | effects | (buffered ? 0x40 : 0));
    for (int code = 0; code < 256; ++code)
        word(Pal_Write, 0xe82000 + 2 * code, 0x4210 + 34 * code);
    word(Pal_Write, 0xe82202, 0xf800);
    /* Put real text in the middle; its priority must remain unchanged. */
    memset(TextDrawWork + 32, 1, 16);
    for (int step = 0; step < 2; ++step) {
        CRTC_FastClr = step;
        memset(GVRAM, step ? 0xaf : 0, sizeof(GVRAM));
        /* TR reads the previous active special area in buffered mode.
         * Start both passes with the same mixed previous line. */
        if (buffered) {
            memset(Grp_LineBuf_Active, 0, width * sizeof(WORD));
            for (int x = 0; x < width; ++x)
                Grp_LineBufSP_Active[x] = (x & 1) ? 0xa55a : 0;
            memset(Grp_LineBufSP2_Active, 0, width * sizeof(WORD));
        }
        memset(buffered ? Grp_LineBuf_Draw : Grp_LineBuf, 0x33, width * sizeof(WORD));
        memset(buffered ? Grp_LineBufSP_Draw : Grp_LineBufSP, 0x44, width * sizeof(WORD));
        memset(buffered ? Grp_LineBufSP2_Draw : Grp_LineBufSP2, 0x55, width * sizeof(WORD));
        memset(ScrBuf, 0x77, width * sizeof(WORD));
        TextDirtyLine[0] = 1;
        WinDraw_DrawLine();
        if (!step) memcpy(expected, ScrBuf, sizeof(expected));
    }
    snprintf(name, sizeof(name),
             "code zero: VC mode %d, pages $%02x, effects $%04x, double buffer %d",
             mode, enables, effects, buffered);
    check(!memcmp(ScrBuf, expected, sizeof(expected)) && GVRAM[0] == 0xaf, name);
    Grp_DoubleBuffer = BG_Regs[8] = 0;
}

static void two_fields(void) {
    CRTC_Init();
    word(CRTC_Write, 0xe80028, 0x0005);
    word(CRTC_Write, 0xe8002a, 2);
    word(CRTC_Write, 0xe80480, 2);
    TextDirtyLine[10] = 0;
    check(CRTC_AdvanceFastClear() && CRTC_FastClr == 2 && TextDirtyLine[10],
          "FC starts exactly once and marks the display dirty");
    TextDirtyLine[10] = 0;
    check(!CRTC_AdvanceFastClear() && CRTC_FastClr == 1 && !TextDirtyLine[10],
          "intermediate field keeps FC active without another erase");
    check(!CRTC_AdvanceFastClear() && !CRTC_FastClr && TextDirtyLine[10],
          "last field marks the display dirty for restoration");
    TextDirtyLine[10] = 0;
    check(!CRTC_AdvanceFastClear() && !TextDirtyLine[10],
          "idle fields do not invalidate the display");
}

int main(void) {
    if (!WinDraw_Init()) return 2;
    probe(0, 0);
    probe(1, 0);
    probe(1, 1);
    two_fields();
    const int modes[][2] = {{0, 15}, {1, 15}, {2, 15}, {3, 15}, {4, 16}};
    const int effects[] = {0, 0x1400, 0x1e00};
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 3; ++j)
            for (int b = 0; b < 2; ++b)
                zero_code(modes[i][0], modes[i][1], effects[j], b);
    /* With only two 4-bit pages, the TR builder is itself opaque. */
    zero_code(0, 3, 0x1e00, 0);
    zero_code(0, 3, 0x1e00, 1);
    WinDraw_Cleanup();
    printf("%d fast-clear failure(s)\n", errors);
    return errors != 0;
}
