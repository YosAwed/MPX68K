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
#include "prop.h"
#include "sysport.h"
#include "bg.h"

/* Headless fixture. Real palette, GVRAM, TVRAM, CRTC and mix routines. */
Win68Conf Config;
WORD VLINE_TOTAL, BG_LineBuf[1600];
DWORD VLINE, vline, VLINEBG, MemByteAccess;
BYTE SysPort[7], BG_Regs[0x12];
long BG_HAdjust, BG_VLINE;
int BG_DoubleBuffer;
WORD *BG_LineBuf_Active = BG_LineBuf, *BG_LineBuf_Draw = BG_LineBuf;
void p6logd(const char *fmt, ...) { (void)fmt; }
void Mouse_ChangePos(void) {}
void FASTCALL BG_DrawLine(int opaque, int gd) { (void)opaque; (void)gd; }
void FASTCALL BG_SwapBuffers(void) {}

void test_end_field(void) {
    CRTC_EndField();
    if (CRTC_AdvanceFastClear())
        GVRAM_FastClear();
}
