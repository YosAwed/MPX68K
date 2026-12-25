// ---------------------------------------------------------------------------------------
//  CRTC.C - CRT Controller / Video Controller
// ---------------------------------------------------------------------------------------

#include	"common.h"
#include	"windraw.h"
#include	"winx68k.h"
#include	"tvram.h"
#include	"gvram.h"
#include	"bg.h"
#include	"m68000.h"
#include	"crtc.h"
#include	"crtc_timing.h"
#include	"sysport.h"


static WORD FastClearMask[16] = {
	0xffff, 0xfff0, 0xff0f, 0xff00, 0xf0ff, 0xf0f0, 0xf00f, 0xf000,
	0x0fff, 0x0ff0, 0x0f0f, 0x0f00, 0x00ff, 0x00f0, 0x000f, 0x0000
};
	BYTE	CRTC_Regs[24*2];
	BYTE	CRTC_Mode = 0;
	DWORD	TextDotX = 768, TextDotY = 512;
	WORD	CRTC_VSTART, CRTC_VEND;
	WORD	CRTC_HSTART, CRTC_HEND;
	DWORD	TextScrollX = 0, TextScrollY = 0;
	DWORD	GrphScrollX[4] = {0, 0, 0, 0};		// 配列にしちゃった…
	DWORD	GrphScrollY[4] = {0, 0, 0, 0};

	BYTE	CRTC_FastClr = 0;
	/* Legacy immediate-copy state retained for software compatibility. */
	static BYTE CRTC_RCFlag[2] = {0, 0};
	BYTE	CRTC_SispScan = 0;
	DWORD	CRTC_FastClrLine = 0;
	WORD	CRTC_FastClrMask = 0;
	WORD	CRTC_IntLine = 0;
	BYTE	CRTC_VStep = 2;
    BYTE CRTC_FieldParity = 0;
	// Register-derived; deliberately not in crtc.h so nothing outside this
	// file can read it and pick up a stride the current raster is not being
	// drawn with. Callers use CRTC_VramRowStepActive.
	static BYTE	CRTC_VramRowStep = 1;
	BYTE	CRTC_VramRowStepActive = 1;
    static CrtcScanMode CRTC_ScanMode = CRTC_SCAN_SLIT;
    static BYTE CRTC_NextFieldParity = 0;
    static BYTE CRTC_FieldInterlaceActive = 0;

	BYTE	VCReg0[2] = {0, 0};
	BYTE	VCReg1[2] = {0, 0};
	BYTE	VCReg2[2] = {0, 0};

	int HSYNC_CLK = 324;
//    extern int VID_MODE, CHANGEAV_TIMING;
 int VID_MODE, CHANGEAV_TIMING;


// -----------------------------------------------------------------------
//   1ラスタあたりのCPUクロック数（名目10MHz単位）
// -----------------------------------------------------------------------
// 旧実装は「固定フレーム長 / VLINE_TOTAL」だった。フレーム長が固定なので
// 垂直レジスタを増やすと1ラスタが短くなって打ち消し合い、垂直設定が実時間の
// ラスタ周期に届かなかった（525ライン60Hz設定では真値317に対し344＝約8%誤差。
// mfp.cのGPIP水平位置がこの値から求まるためゲストから見える誤差になる）。
//
// ラスタ周期は物理的に水平タイミング（R00とドットクロック＝R20・HRL）だけで
// 決まり、垂直レジスタには依存しない。フレーム全体のvalid判定で門を作ると、
// レジスタを順に書き換える途中で一時的に不正となり古い値が残ってしまうため、
// ここでは水平パラメータのみを見る（h_totalは常に1以上）。
void CRTC_UpdateHSyncClock(void)
{
	CrtcTiming t;
	unsigned long long num, den;

	CrtcTiming_FromRegs(CRTC_Regs, (SysPort[4] >> 1) & 1, &t);
	CrtcTiming_CyclesPerRaster(&t, 10000000, &num, &den);
	if (den && (num / den) > 0)
		HSYNC_CLK = (int)(num / den);
	else	// 退避経路：ドットクロックが異常なときだけ従来式に戻す
		HSYNC_CLK = ((CRTC_Regs[0x29]&0x10)?VSYNC_HIGH:VSYNC_NORM)/(VLINE_TOTAL?VLINE_TOTAL:1);
}


// -----------------------------------------------------------------------
//   垂直走査の展開: TextDotY と CRTC_VStep
// -----------------------------------------------------------------------
// R06/R07/R20 のいずれが変わっても同じ導出をするため、3箇所に重複していた
// 同一コードを1つにまとめ、XEiJと同じ VRES>HF のインターレース判定を使う。
//
void CRTC_UpdateVerticalScan(void)
{
    CRTC_ScanMode = CrtcTiming_DecodeScanMode(CRTC_Regs[0x29]);
    CRTC_VramRowStep = 1;

    TextDotY = CRTC_VEND - CRTC_VSTART;
    if (CRTC_ScanMode == CRTC_SCAN_DOUBLE) {
        TextDotY /= 2;
        CRTC_VStep = 1;
    } else if (CRTC_ScanMode == CRTC_SCAN_INTERLACE) {
        TextDotY *= 2;
        CRTC_VStep = 4;
    } else {
        CRTC_VStep = 2;
    }
}


// -----------------------------------------------------------------------
//   1ラスタ分の走査状態を確定する
// -----------------------------------------------------------------------
// 描画ルーチンは行ストライドを引数ではなくグローバル経由で読むため、
// ラスタ開始時にここで確定させる。レジスタ由来の値を crtc.c の外から
// 読ませないためにこの関数を置いている(ヘッダの不変条件)。
// 走査モードとストライドを同時に確定する。VSTART/VEND はフレーム
// ループが同じ hsync で自前のローカルに取る。
CrtcScanMode CRTC_LatchScanState(void)
{
    CRTC_VramRowStepActive = CRTC_VramRowStep;
    return CRTC_ScanMode;
}


// -----------------------------------------------------------------------
//   フィールドパリティ
// -----------------------------------------------------------------------
int CRTC_BeginField(void)
{
    BYTE interlace = CRTC_ScanMode == CRTC_SCAN_INTERLACE;
    int changed = interlace != CRTC_FieldInterlaceActive;

    if (changed)
        CRTC_NextFieldParity = 0;
    CRTC_FieldInterlaceActive = interlace;
    CRTC_FieldParity = interlace ? CRTC_NextFieldParity : 0;
    return changed;
}

void CRTC_EndField(void)
{
    CRTC_NextFieldParity = CRTC_FieldInterlaceActive
        ? (CRTC_FieldParity ^ 1) : 0;
}

// Keep the existing field boundary and duration. CRTC_Mode bit 1 includes
// pending requests; only the nonzero counter also affects display/readback.
int CRTC_AdvanceFastClear(void)
{
    if (!(CRTC_Mode & 2))
        return 0;

    if (CRTC_FastClr) {
        if (--CRTC_FastClr == 0) {
            CRTC_Mode &= (BYTE)~2;
            // Even a static, unselected front page must be fetched again.
            TVRAM_SetAllDirty();
        }
        return 0;
    }

    CRTC_FastClr = (CRTC_Regs[0x29] & 0x10) ? 1 : 2;
    TVRAM_SetAllDirty();
    return 1;
}


// -----------------------------------------------------------------------
//   らすたーこぴー
// -----------------------------------------------------------------------
static void CRTC_RasterCopy(void)
{
	DWORD src, dst, line;

	line = (((DWORD)CRTC_Regs[0x2d])<<2);
	src = (((DWORD)CRTC_Regs[0x2c])<<9);
	dst = (((DWORD)CRTC_Regs[0x2d])<<9);

	/* No selected plane or an identical source/destination is a no-op. */
	if (!(CRTC_Regs[0x2b] & 0x0f) || src == dst)
		return;

#ifdef USE_ASM
	if (CRTC_Regs[0x2b]&1)
		_asm
		{
			mov	ebx, src
			mov	edx, dst
			mov	cl, 128
		loop0:
			mov	eax, dword ptr TVRAM[ebx]
			mov	dword ptr TVRAM[edx], eax
			add	ebx, 4
			add	edx, 4
			dec	cl
			jnz	loop0
		}
	if (CRTC_Regs[0x2b]&2)
		_asm
		{
			mov	ebx, src
			mov	edx, dst
			mov	cl, 128
		loop1:
			mov	eax, dword ptr TVRAM[ebx+0x20000]
			mov	dword ptr TVRAM[edx+0x20000], eax
			add	ebx, 4
			add	edx, 4
			dec	cl
			jnz	loop1
		}
	if (CRTC_Regs[0x2b]&4)
		_asm
		{
			mov	ebx, src
			mov	edx, dst
			mov	cl, 128
		loop2:
			mov	eax, dword ptr TVRAM[ebx+0x40000]
			mov	dword ptr TVRAM[edx+0x40000], eax
			add	ebx, 4
			add	edx, 4
			dec	cl
			jnz	loop2
		}
	if (CRTC_Regs[0x2b]&8)
		_asm
		{
			mov	ebx, src
			mov	edx, dst
			mov	cl, 128
		loop3:
			mov	eax, dword ptr TVRAM[ebx+0x60000]
			mov	dword ptr TVRAM[edx+0x60000], eax
			add	ebx, 4
			add	edx, 4
			dec	cl
			jnz	loop3
		}

	_asm
	{
		mov	ecx, line
		sub	ecx, TextScrollY
		and	ecx, 1023
		mov	dl, 4
	rcdirtylp:
		mov	byte ptr TextDirtyLine[ecx], 1
		inc	cx
		and	cx, 1023
		dec	dl
		jnz	rcdirtylp
	}
#elif defined(USE_GAS) && defined(__i386__)
	if (CRTC_Regs[0x2b] & 1) {
		asm (
			"mov	%0, %%ebx;"
			"mov	%1, %%edx;"
			"mov	$128, %%cl;"
		"0:"
			"mov	TVRAM(%%ebx), %%eax;"
			"mov	%%eax, TVRAM(%%edx);"
			"add	$4, %%ebx;"
			"add	$4, %%edx;"
			"dec	%%cl;"
			"jnz	0b;"
		: /* output: nothing */
		: "m" (src), "m" (dst)
		: "ax", "bx", "cx", "dx", "memory");
	}

	if (CRTC_Regs[0x2b] & 2) {
		asm (
			"mov	%0, %%ebx;"
			"mov	%1, %%edx;"
			"mov	$128, %%cl;"
		"0:"
			"mov	TVRAM + 0x20000(%%ebx), %%eax;"
			"mov	%%eax, TVRAM + 0x20000(%%edx);"
			"add	$4, %%ebx;"
			"add	$4, %%edx;"
			"dec	%%cl;"
			"jnz	0b;"
		: /* output: nothing */
		: "m" (src), "m" (dst)
		: "ax", "bx", "cx", "dx", "memory");
	}

	if (CRTC_Regs[0x2b] & 4) {
		asm (
			"mov	%0, %%ebx;"
			"mov	%1, %%edx;"
			"mov	$128, %%cl;"
		"0:"
			"mov	TVRAM + 0x40000(%%ebx), %%eax;"
			"mov	%%eax, TVRAM + 0x40000(%%edx);"
			"add	$4, %%ebx;"
			"add	$4, %%edx;"
			"dec	%%cl;"
			"jnz	0b;"
		: /* output: nothing */
		: "m" (src), "m" (dst)
		: "ax", "bx", "cx", "dx", "memory");
	}

	if (CRTC_Regs[0x2b] & 8) {
		asm (
			"mov	%0, %%ebx;"
			"mov	%1, %%edx;"
			"mov	$128, %%cl;"
		"0:"
			"mov	TVRAM + 0x60000(%%ebx), %%eax;"
			"mov	%%eax, TVRAM + 0x60000(%%edx);"
			"add	$4, %%ebx;"
			"add	$4, %%edx;"
			"dec	%%cl;"
			"jnz	0b;"
		: /* output: nothing */
		: "m" (src), "m" (dst)
		: "ax", "bx", "cx", "dx", "memory");
	}

	asm (
		"mov	%0, %%ecx;"
		"sub	(%1), %%ecx;"
		"and	$1023, %%ecx;"
		"mov	$4, %%dl;"
	"0:"
		"movb	$1, TextDirtyLine(%%ecx);"
		"inc	%%ecx;"
		"and	$1023, %%ecx;"
		"dec	%%dl;"
		"jnz	0b;"
	: /* output: nothing */
	: "m" (line), "g" (TextScrollY)
	: "cx", "dx", "memory");
#else /* !USE_ASM && !(USE_GAS && __i386__) */
{
	static const DWORD off[4] = { 0, 0x20000, 0x40000, 0x60000 };
	int i, bit;

	for (bit = 0; bit < 4; bit++) {
		if (CRTC_Regs[0x2b] & (1 << bit)) {
			memmove(&TVRAM[dst + off[bit]], &TVRAM[src + off[bit]],
			    sizeof(DWORD) * 128);
		}
	}

	line = (line - TextScrollY) & 0x3ff;
	for (i = 0; i < 4; i++) {
		TextDirtyLine[line] = 1;
		line = (line + 1) & 0x3ff;
	}
}
#endif	/* USE_ASM */

	TVRAM_RCUpdate();
}


// -----------------------------------------------------------------------
//   水平フロントポーチ
// -----------------------------------------------------------------------
// 動作ポートbit3はラスタコピーの開始トリガーではなく持続スイッチ。
// ONの間は、レジスタ書き込み時ではなく各水平フロントポーチで実行する。
void CRTC_HorizontalFrontPorch(void)
{
	if (CRTC_Mode & 8)
		CRTC_RasterCopy();
}


// -----------------------------------------------------------------------
//   びでおこんとろーるれじすた
// -----------------------------------------------------------------------
// Reg0の色モードは、ぱっと見CRTCと同じだけど役割違うので注意。
// CRTCはGVRAMへのアクセス方法（メモリマップ上での見え方）が変わるのに対し、
// VCtrlは、GVRAM→画面の展開方法を制御する。
// つまり、アクセス方法（CRTC）は16bitモードで、表示は256色モードってな使い
// 方も許されるのれす。
// コットン起動時やYs（電波版）OPなどで使われてまふ。

BYTE FASTCALL VCtrl_Read(DWORD adr)
{
	BYTE ret = 0xff;
	switch(adr&0x701)
	{
	case 0x400:
	case 0x401:
		ret = VCReg0[adr&1];
		break;
	case 0x500:
	case 0x501:
		ret = VCReg1[adr&1];
		break;
	case 0x600:
	case 0x601:
		ret = VCReg2[adr&1];
		break;
	}
	return ret;
}


void FASTCALL VCtrl_Write(DWORD adr, BYTE data)
{
	switch(adr&0x701)
	{
	case 0x401:
		if (VCReg0[adr&1] != data)
		{
			VCReg0[adr&1] = data;
			TVRAM_SetAllDirty();
		}
		break;
	case 0x500:
	case 0x501:
		if (VCReg1[adr&1] != data)
		{
			VCReg1[adr&1] = data;
			TVRAM_SetAllDirty();
		}
		break;
	case 0x600:
	case 0x601:
		if (VCReg2[adr&1] != data)
		{
			VCReg2[adr&1] = data;
			TVRAM_SetAllDirty();
		}
		break;
	}
}


// -----------------------------------------------------------------------
//   CRTCれじすた
// -----------------------------------------------------------------------
// レジスタアクセスのコードが汚い ^^;

void CRTC_Init(void)
{
	ZeroMemory(CRTC_Regs, 48);
	CRTC_Mode = 0;
	CRTC_FastClr = 0;
	CRTC_FastClrLine = 0;
	CRTC_FastClrMask = 0;
	CRTC_RCFlag[0] = 0;
	CRTC_RCFlag[1] = 0;
	// Derived from R20, so it has to follow the registers back to zero.
	// The draw routines used to read R20 directly and so reset implicitly;
	// now that the stride is cached, a reset out of the 1024-line mode
    // would otherwise keep stale scan state after leaving interlace.
    CRTC_VramRowStep = 1;
    CRTC_VramRowStepActive = 1;
    CRTC_ScanMode = CRTC_SCAN_SLIT;
    CRTC_FieldParity = 0;
    CRTC_NextFieldParity = 0;
    CRTC_FieldInterlaceActive = 0;
    TextScrollX = 0;
    TextScrollY = 0;
	ZeroMemory(GrphScrollX, sizeof(GrphScrollX));
	ZeroMemory(GrphScrollY, sizeof(GrphScrollY));
}


// $E80400-$E807FF repeats every $100 bytes; in each $100 block the upper
// half ($x80-$xFF) repeats the 2-byte operation port $E80480/$E80481
// (XEiJ MemoryMappedDevice). Its low byte is at the odd addresses.
static int CRTC_IsOpPortLow(DWORD adr)
{
	DWORD aa = adr & 0x7ff;
	return aa >= 0x400 && (aa & 0x80) && (aa & 1);
}

BYTE FASTCALL CRTC_Read(DWORD adr)
{
	if (adr<0xe803ff) {
		int reg = adr&0x3f;
		if ( (reg>=0x28)&&(reg<=0x2b) ) return CRTC_Regs[reg];
		else return 0;
	} else if ( CRTC_IsOpPortLow(adr) ) {
// FastClearの注意点：
// FastClrビットに1を書き込むと、その時点ではReadBackしても1は見えない。
// 1書き込み後の最初の垂直帰線期間で1が立ち、消去を開始する。
// 1垂直同期期間で消去がおわり、0に戻る……らしひ（PITAPAT）
		// Only raster copy (bit3) and fast clear in progress (bit1) read back.
		return (BYTE)((CRTC_Mode & 0x08) | (CRTC_FastClr ? 0x02 : 0x00));
	}
	else
		return 0x00;
}


void FASTCALL CRTC_Write(DWORD adr, BYTE data)
{
	BYTE reg = (BYTE)(adr&0x3f);
	int old_vidmode = VID_MODE;
	if (adr<0xe80400)
	{
		if ( reg>=0x30 ) return;
		if (CRTC_Regs[reg]==data) return;
		CRTC_Regs[reg] = data;
		TVRAM_SetAllDirty();
		switch(reg)
		{
		case 0x00:
		case 0x01:
			// R00 (h_total) sets the raster period; the old fixed-frame
			// formula ignored it entirely.
			CRTC_UpdateHSyncClock();
			break;
		case 0x04:
		case 0x05:
			CRTC_HSTART = (((WORD)CRTC_Regs[0x4]<<8)+CRTC_Regs[0x5]);
			TextDotX = (CRTC_HEND-CRTC_HSTART)*8;
			BG_HAdjust = ((long)BG_Regs[0x0d]-(CRTC_HSTART+4))*8;				// 水平方向は解像度による1/2はいらない？（Tetris）
			WinDraw_ChangeSize();
			break;
		case 0x06:
		case 0x07:
			CRTC_HEND = (((WORD)CRTC_Regs[0x6]<<8)+CRTC_Regs[0x7]);
			TextDotX = (CRTC_HEND-CRTC_HSTART)*8;
			WinDraw_ChangeSize();
			break;
		case 0x08:
		case 0x09:
			VLINE_TOTAL = (((WORD)CRTC_Regs[8]<<8)+CRTC_Regs[9]);
			CRTC_UpdateHSyncClock();
			break;
		case 0x0c:
		case 0x0d:
			CRTC_VSTART = (((WORD)CRTC_Regs[0xc]<<8)+CRTC_Regs[0xd]);
			BG_VLINE = ((long)BG_Regs[0x0f]-CRTC_VSTART)/((BG_Regs[0x11]&4)?1:2);	// BGとその他がずれてる時の差分
			CRTC_UpdateVerticalScan();
			WinDraw_ChangeSize();
			break;
		case 0x0e:
		case 0x0f:
			CRTC_VEND = (((WORD)CRTC_Regs[0xe]<<8)+CRTC_Regs[0xf]);
			CRTC_UpdateVerticalScan();
			WinDraw_ChangeSize();
			break;
		case 0x28:
			TVRAM_SetAllDirty();
			break;
		case 0x29:
			CRTC_UpdateHSyncClock();
			VID_MODE = CRTC_Regs[0x29]&0x10;
			CRTC_UpdateVerticalScan();
			if (VID_MODE != old_vidmode)
			{
				old_vidmode = VID_MODE;
				CHANGEAV_TIMING=1;
			}
			WinDraw_ChangeSize();
			break;
		case 0x12:
		case 0x13:
			CRTC_IntLine = (((WORD)CRTC_Regs[0x12]<<8)+CRTC_Regs[0x13])&1023;
			break;
		case 0x14:
		case 0x15:
			TextScrollX = (((DWORD)CRTC_Regs[0x14]<<8)+CRTC_Regs[0x15])&1023;
			break;
		case 0x16:
		case 0x17:
			TextScrollY = (((DWORD)CRTC_Regs[0x16]<<8)+CRTC_Regs[0x17])&1023;
			break;
		case 0x18:
		case 0x19:
			GrphScrollX[0] = (((DWORD)CRTC_Regs[0x18]<<8)+CRTC_Regs[0x19])&1023;
			break;
		case 0x1a:
		case 0x1b:
			GrphScrollY[0] = (((DWORD)CRTC_Regs[0x1a]<<8)+CRTC_Regs[0x1b])&1023;
			break;
		case 0x1c:
		case 0x1d:
			GrphScrollX[1] = (((DWORD)CRTC_Regs[0x1c]<<8)+CRTC_Regs[0x1d])&511;
			break;
		case 0x1e:
		case 0x1f:
			GrphScrollY[1] = (((DWORD)CRTC_Regs[0x1e]<<8)+CRTC_Regs[0x1f])&511;
			break;
		case 0x20:
		case 0x21:
			GrphScrollX[2] = (((DWORD)CRTC_Regs[0x20]<<8)+CRTC_Regs[0x21])&511;
			break;
		case 0x22:
		case 0x23:
			GrphScrollY[2] = (((DWORD)CRTC_Regs[0x22]<<8)+CRTC_Regs[0x23])&511;
			break;
		case 0x24:
		case 0x25:
			GrphScrollX[3] = (((DWORD)CRTC_Regs[0x24]<<8)+CRTC_Regs[0x25])&511;
			break;
		case 0x26:
		case 0x27:
			GrphScrollY[3] = (((DWORD)CRTC_Regs[0x26]<<8)+CRTC_Regs[0x27])&511;
			break;
		case 0x2a:
		case 0x2b:
			break;
		case 0x2c:				// Keep the legacy R22 completion trigger.  Software such
		case 0x2d:				// as IOCS updates the source/destination while RC stays on.
			CRTC_RCFlag[reg-0x2c] = 1;
			if ((CRTC_Mode & 8) && CRTC_RCFlag[1])
			{
				CRTC_RasterCopy();
				CRTC_RCFlag[0] = 0;
				CRTC_RCFlag[1] = 0;
			}
			break;
		}
	}
	else if (CRTC_IsOpPortLow(adr))
	{					// CRTC動作ポート
		CRTC_Mode = (data|(CRTC_Mode&2));
		if (CRTC_Mode & 8)
		{
			/* Keep the compatibility trigger in addition to the real
			 * horizontal-front-porch execution in CRTC_HorizontalFrontPorch(). */
			CRTC_RasterCopy();
			CRTC_RCFlag[0] = 0;
			CRTC_RCFlag[1] = 0;
		}
		if (CRTC_Mode&2)		// 高速クリア
		{
			CRTC_FastClrLine = vline;
						// この時点のマスクが有効らしい（クォース）
			CRTC_FastClrMask = FastClearMask[CRTC_Regs[0x2b]&15];
/*{
FILE *fp;
fp=fopen("_crtc.txt", "a");
fprintf(fp, "FastClr\n");
fclose(fp);
}*/
		}
	}
}
