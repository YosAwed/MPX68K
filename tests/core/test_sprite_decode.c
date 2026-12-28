/* Host-side test for the sprite controller's address decode. In the CRT modes
 * where R20 bits 4-0 are %1??1? the sprite registers ($EB0000-$EB07FF) and
 * PCG/BG ($EB8000-$EBFFFF) are not decoded, so an access is a bus error
 * (STUDIO KAMADA, X68000 bugs, ROM #19: IOCS _SP_INIT in modes 18/19).
 *
 * This runs the real 68000 core against the real memory map (mem_wrap.c);
 * every device other than the sprite controller is a stub. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "crtc_timing.h"
#include "dmac.h"
#define TEST_DEVICE_MEMORY
#include "test_mpu.h"
#ifdef HAVE_C68K
#include "../../X68000 Shared/px68k/m68000/m68000.h"
/* The standalone memory-map fixture links C68K without the app wrapper. */
UINT32 m68000_get_reg(int reg)
{
    if (reg == M68K_PC) return C68k_Get_PC(&C68K);
    if (reg == M68K_SR) return C68k_Get_SR(&C68K);
    if (reg >= M68K_A0 && reg <= M68K_A7) return C68k_Get_AReg(&C68K, reg - M68K_A0);
    if (reg >= M68K_D0 && reg <= M68K_D7) return C68k_Get_DReg(&C68K, reg - M68K_D0);
    return 0;
}
#endif

static int failures = 0;

#define CHECK(cond, name) do { \
    if (cond) { \
        printf("PASS: %s\n", name); \
    } else { \
        printf("FAIL: %s (%s:%d)\n", name, __FILE__, __LINE__); \
        failures++; \
    } \
} while (0)

/* ---- what mem_wrap.c needs from the rest of the emulator ---- */
BYTE CRTC_Regs[48];
BYTE *GVRAM, *TVRAM, *SCSIIPL, *SRAM;
extern BYTE *MEM;
extern DWORD BusErrFlag;
extern DWORD BusErrAdr;

static int bg_reads, bg_writes;
static DWORD bg_last_adr;
BYTE FASTCALL BG_Read(DWORD adr) { bg_reads++; bg_last_adr = adr; return 0x5a; }
void FASTCALL BG_Write(DWORD adr, BYTE data) { (void)data; bg_writes++; bg_last_adr = adr; }
static int pal_writes;
void FASTCALL Pal_Write(DWORD adr, BYTE data) { (void)adr; (void)data; pal_writes++; }

#define RD(n) BYTE FASTCALL n(DWORD a) { (void)a; return 0xff; }
#define WR(n) void FASTCALL n(DWORD a, BYTE d) { (void)a; (void)d; }
RD(ADPCM_Read) WR(ADPCM_Write) RD(CRTC_Read) WR(CRTC_Write)
RD(FDC_Read) WR(FDC_Write) RD(GVRAM_Read) WR(GVRAM_Write) RD(IOC_Read) WR(IOC_Write)
RD(MFP_Read) WR(MFP_Write) RD(MIDI_Read) WR(MIDI_Write) RD(PIA_Read) WR(PIA_Write)
RD(Pal_Read) RD(RTC_Read) WR(RTC_Write) RD(SASI_Read) WR(SASI_Write)
RD(SCC_Read) WR(SCC_Write) RD(SCSI_Read) WR(SCSI_Write) RD(SRAM_Read) WR(SRAM_Write)
RD(SysPort_Read) WR(SysPort_Write) RD(TVRAM_Read) WR(TVRAM_Write)
RD(VCtrl_Read) WR(VCtrl_Write) RD(WINDRV_Read) WR(WINDRV_Write)
BYTE FASTCALL OPM_Read(WORD a) { (void)a; return 0; }
void FASTCALL OPM_Write(DWORD r, BYTE v) { (void)r; (void)v; }
void p6logd(const char *fmt, ...) { (void)fmt; }
/* dmac.c is the real one; these are what it needs from the rest. */
void IRQH_Int(BYTE irq, void *handler) { (void)irq; (void)handler; }
void IRQH_IRQCallBack(BYTE irq) { (void)irq; }
int FDC_IsDataReady(void) { return 0; }
int SASI_IsReady(void) { return 0; }
int ADPCM_IsReady(void) { return 0; }
int FUK_IsActive(void) { return 0; }
BYTE FUK_FilterDmaCsr(BYTE csr) { return csr; }

BYTE cpu_readmem24(DWORD addr);
WORD cpu_readmem24_word(DWORD addr);
void cpu_writemem24(DWORD addr, BYTE val);
void cpu_writemem24_word(DWORD addr, WORD val);
BYTE dma_readmem24(DWORD addr);
void dma_writemem24(DWORD addr, BYTE val);

static u32 FASTCALL rb(const u32 a) { return cpu_readmem24(a); }
static u32 FASTCALL rw(const u32 a) { return cpu_readmem24_word(a); }
static void FASTCALL wb(const u32 a, u32 d) { cpu_writemem24(a, (BYTE)d); }
static void FASTCALL ww(const u32 a, u32 d) { cpu_writemem24_word(a, (WORD)d); }
static s32 FASTCALL int_ack(s32 level) { (void)level; return C68K_INT_ACK_AUTOVECTOR; }

static void poke16(u32 adr, u32 v) { MEM[adr ^ 1] = (BYTE)(v >> 8); MEM[(adr + 1) ^ 1] = (BYTE)v; }
static void poke32(u32 adr, u32 v) { poke16(adr, v >> 16); poke16(adr + 2, v & 0xffff); }
static u32 peek16(u32 adr) { return (u32)(MEM[adr ^ 1] << 8) | MEM[(adr + 1) ^ 1]; }
static u32 peek32(u32 adr) { return (peek16(adr) << 16) | peek16(adr + 2); }

/* Runs one access instruction (len bytes at $400) with R20 = r20.
 * Returns 1 when the bus error handler ran, 0 when the program ran on. */
static int run(BYTE r20, const u32 *words, int n)
{
    int i;
    memset(MEM, 0, 0x10000);
    poke32(0x0000, 0x00008000);        /* initial SSP */
    poke32(0x0004, 0x00000400);        /* initial PC */
    poke32(0x0008, 0x00000500);        /* bus error vector */
    poke16(0x0500, 0x70ff);            /* handler: moveq #-1,d0 */
    poke16(0x0502, 0x60fe);            /*          bra.s *      */
    for (i = 0; i < n; i++)
        poke16(0x0400 + 2 * i, words[i]);
    poke16(0x0400 + 2 * n, 0x7001);    /* moveq #1,d0 */
    poke16(0x0402 + 2 * n, 0x60fe);    /* bra.s *     */
    CRTC_Regs[0x29] = r20;
    bg_reads = bg_writes = 0;
    bg_last_adr = 0;
    pal_writes = 0;
    C68k_Reset(&C68K);
    C68k_Exec(&C68K, 200);
    return C68k_Get_DReg(&C68K, 0) == 0xffffffff;
}

/* R20 low bytes. Modes 16/17 (768x512) are %10110, 1024x848 is %11010,
 * 640x480 is %10111; 512x512 31kHz is %10101 and 256x256 15kHz %00000. */
#define R20_768x512   0x16
#define R20_1024x848  0x1a
#define R20_640x480   0x17
#define R20_512x512   0x15
#define R20_256x256   0x00

static void test_predicate(void)
{
    int r, ok = 1;
    for (r = 0; r < 0x20; r++) {
        int want = !((r & 0x10) && (r & 0x02));
        if (CrtcTiming_SpriteAreaDecoded((BYTE)r, 0xeb0000) != want) ok = 0;
        if (CrtcTiming_SpriteAreaDecoded((BYTE)r, 0xebfffe) != want) ok = 0;
        /* the upper bits of R20 (low byte) do not take part */
        if (CrtcTiming_SpriteAreaDecoded((BYTE)(r | 0xe0), 0xeb0000) != want) ok = 0;
    }
    CHECK(ok, "predicate: undecoded exactly when R20 is %1??1?");
    CHECK(!CrtcTiming_SpriteAreaDecoded(R20_1024x848, 0xeb07ff), "predicate: $EB07FF is in the sprite register range");
    CHECK(CrtcTiming_SpriteAreaDecoded(R20_1024x848, 0xeb0800), "predicate: BG registers at $EB0800 stay decoded");
    CHECK(CrtcTiming_SpriteAreaDecoded(R20_1024x848, 0xeb7fff), "predicate: $EB7FFF stays decoded");
    CHECK(!CrtcTiming_SpriteAreaDecoded(R20_1024x848, 0xeb8000), "predicate: PCG at $EB8000 is not decoded");
    CHECK(!CrtcTiming_SpriteAreaDecoded(R20_1024x848, 0xffeb0000), "predicate: only 24 address bits count");
}

static void test_cpu(void)
{
    static const u32 tst_sp[]   = { 0x4a39, 0x00eb, 0x0000 };            /* tst.b $EB0000          */
    static const u32 move_pcg[] = { 0x33fc, 0x1234, 0x00eb, 0x8000 };    /* move.w #$1234,$EB8000  */
    static const u32 move_bg[]  = { 0x33fc, 0x0001, 0x00eb, 0x0808 };    /* move.w #1,$EB0808      */
    static const u32 move_l_edge[] = { 0x23fc, 0x0000, 0x0123, 0x00eb, 0x07fe }; /* move.l #$123,$EB07FE */
    u32 sp;

    CHECK(run(R20_1024x848, tst_sp, 3), "1024x848: reading $EB0000 is a bus error");
    sp = C68k_Get_AReg(&C68K, 7);
    CHECK(sp == 0x8000 - 14 && peek32(sp + 2) == 0x00eb0000, "1024x848: frame holds $EB0000");
    CHECK(bg_reads == 0, "1024x848: the sprite controller was not read");

    CHECK(run(R20_640x480, move_pcg, 4), "640x480: writing PCG is a bus error");
    CHECK(bg_writes == 0, "640x480: PCG was not written");

    CHECK(run(R20_768x512, tst_sp, 3), "768x512: reading $EB0000 is a bus error");

    /* The first word faults; the 68000 aborts the instruction, so the second
     * word never reaches the BG register at $EB0800. */
    CHECK(run(R20_1024x848, move_l_edge, 5), "1024x848: MOVE.L to $EB07FE is a bus error");
    CHECK(bg_writes == 0, "1024x848: the faulting MOVE.L does not write $EB0800");

    CHECK(!run(R20_1024x848, move_bg, 4), "1024x848: BG register write runs on");
    CHECK(bg_writes == 2 && bg_last_adr == 0xeb0809, "1024x848: BG register reached the controller");

    CHECK(!run(R20_512x512, tst_sp, 3), "512x512: reading $EB0000 runs on");
    CHECK(bg_reads == 1 && bg_last_adr == 0xeb0000, "512x512: the sprite controller was read");

    CHECK(!run(R20_256x256, move_pcg, 4), "256x256: writing PCG runs on");
    CHECK(bg_writes == 2, "256x256: PCG was written");
}

/* The cycles a faulting instruction would run after the fault are dropped
 * whatever they address, not only in the sprite area. */
static void test_abort(void)
{
    static const u32 sp_to_pal[]  = { 0x33f9, 0x00eb, 0x0000, 0x00e8, 0x2000 }; /* move.w $EB0000,$E82000 */
    static const u32 sp_to_ram[]  = { 0x33f9, 0x00eb, 0x0000, 0x0000, 0x1000 }; /* move.w $EB0000,$1000   */
    static const u32 midi_to_pal[] = { 0x33f9, 0x00ea, 0xfa10, 0x00e8, 0x2000 }; /* move.w $EAFA10,$E82000 */

    CHECK(run(R20_1024x848, sp_to_pal, 5), "abort: MOVE.W $EB0000,$E82000 is a bus error");
    CHECK(pal_writes == 0, "abort: the palette is not written after the faulting read");

    CHECK(run(R20_1024x848, sp_to_ram, 5), "abort: MOVE.W $EB0000,$1000 is a bus error");
    CHECK(peek16(0x1000) == 0, "abort: RAM is not written after the faulting read");

    CHECK(run(R20_512x512, midi_to_pal, 5), "abort: reading the absent second MIDI board is a bus error");
    CHECK(pal_writes == 0, "abort: the palette is not written after the MIDI fault");

    CHECK(!run(R20_512x512, sp_to_pal, 5), "abort: decoded MOVE.W $EB0000,$E82000 runs on");
    CHECK(pal_writes == 2, "abort: decoded MOVE.W writes the palette");
}

/* A DMA transfer that touches the area ends in the DMAC (BusErrFlag), not in
 * the CPU's exception. */
static void test_dma(void)
{
    CRTC_Regs[0x29] = R20_1024x848;
    BusErrFlag = 0;
    bg_reads = bg_writes = 0;
    (void)dma_readmem24(0xeb0000);
    CHECK(BusErrFlag == 1 && BusErrAdr == 0xeb0000, "dma: read reports a bus error to the DMAC");
    BusErrFlag = 0;
    dma_writemem24(0xeb8000, 0);
    CHECK(BusErrFlag == 2 && BusErrAdr == 0xeb8000, "dma: write reports a bus error to the DMAC");
    CHECK(bg_reads == 0 && bg_writes == 0, "dma: the controller was not touched");

    CRTC_Regs[0x29] = R20_512x512;
    BusErrFlag = 0;
    (void)dma_readmem24(0xeb0000);
    CHECK(BusErrFlag == 0 && bg_reads == 1, "dma: decoded modes read normally");
}

/* A DMAC channel set up for one transfer: auto-request at full rate (REQG=01),
 * memory to device, so MAR is the source and DAR the destination. */
static void dmac_setup(BYTE dcr, BYTE ocr)
{
    memset(DMA, 0, sizeof(DMA));
    BusErrFlag = 0;
    DMA[0].DCR = dcr;
    DMA[0].OCR = ocr | 0x01;
}

/* The DMAC's own view of a fault in the area: the transfer stops, CER says
 * which access failed, and BusErrFlag is not left for the CPU. */
static void test_dmac(void)
{
    CRTC_Regs[0x29] = R20_1024x848;

    /* Word transfer from $EB0000 to an odd destination: the source read faults
     * first, so the DMAC reports a memory bus error (CER $09), not the
     * destination's alignment. */
    dmac_setup(0x08, 0x10);
    DMA[0].MAR = 0xeb0000;
    DMA[0].DAR = 0x1001;
    DMA[0].MTC = 1;
    DMA[0].CSR = 0x08;
    DMA_Exec(0);
    CHECK(DMA[0].CER == 0x09, "dmac: word read fault with an odd destination reports CER $09");
    CHECK((DMA[0].CSR & 0x10) && !(DMA[0].CSR & 0x80), "dmac: word read fault ends in an error, not completion");
    CHECK(BusErrFlag == 0, "dmac: word read fault leaves no BusErrFlag");

    /* The DMAERR choice in DMA_Exec follows the direction whether or not the
     * channel interrupts (CCR bit 3): device to memory reads the device
     * address, so the read fault is a device bus error (CER $0A)... */
    dmac_setup(0x08, 0x90);
    DMA[0].DAR = 0xeb0000;
    DMA[0].MAR = 0x1000;
    DMA[0].MTC = 1;
    DMA[0].CSR = 0x08;
    DMA_Exec(0);
    CHECK(DMA[0].CER == 0x0a, "dmac: device-to-memory read fault reports CER $0A");

    /* ...and memory to device with interrupts on is still CER $09. */
    dmac_setup(0x08, 0x10);
    DMA[0].MAR = 0xeb0000;
    DMA[0].DAR = 0x1000;
    DMA[0].MTC = 1;
    DMA[0].CSR = 0x08;
    DMA[0].CCR = 0x88;
    DMA_Exec(0);
    CHECK(DMA[0].CER == 0x09, "dmac: memory-to-device read fault reports CER $09 with interrupts on");

    /* The same for a long-word transfer. */
    dmac_setup(0x08, 0x20);
    DMA[0].MAR = 0xeb0000;
    DMA[0].DAR = 0x1001;
    DMA[0].MTC = 1;
    DMA[0].CSR = 0x08;
    DMA_Exec(0);
    CHECK(DMA[0].CER == 0x09, "dmac: long read fault with an odd destination reports CER $09");

    /* A clean word read to an odd destination still fails on the destination
     * (device address error, CER $06). */
    CRTC_Regs[0x29] = R20_512x512;
    dmac_setup(0x08, 0x10);
    DMA[0].MAR = 0x1000;
    DMA[0].DAR = 0x2001;
    DMA[0].MTC = 1;
    DMA[0].CSR = 0x08;
    DMA_Exec(0);
    CHECK(DMA[0].CER == 0x06, "dmac: clean read to an odd destination reports CER $06");
    CRTC_Regs[0x29] = R20_1024x848;

    /* Link array chain whose first descriptor is in the area: started through
     * the CCR, the channel reports a base address bus error (CER $0B) and does
     * not start a transfer from the all-ones descriptor. */
    dmac_setup(0x08, 0x1c);
    DMA[0].BAR = 0xeb0000;
    DMA_Write(0xe84007, 0x80);
    CHECK(DMA[0].CER == 0x0b, "dmac: first link descriptor in the area reports CER $0B");
    CHECK(!(DMA[0].CCR & 0x80) && !(DMA[0].CSR & 0x08), "dmac: the channel is not left active");
    CHECK(!(DMA[0].CSR & 0x80), "dmac: no transfer ran from the faulting descriptor");
    CHECK(BusErrFlag == 0, "dmac: no BusErrFlag is left for cpu_writemem24");

    /* Array chain with an odd base address: base address error (CER $07). */
    CRTC_Regs[0x29] = R20_512x512;
    dmac_setup(0x08, 0x18);
    DMA[0].BAR = 0x1001;
    DMA[0].BTC = 1;
    DMA_Write(0xe84007, 0x80);
    CHECK(DMA[0].CER == 0x07, "dmac: odd first array descriptor reports CER $07");
    CHECK(BusErrFlag == 0, "dmac: the address error is not left in BusErrFlag");

    /* A readable first descriptor still starts the transfer. */
    memset(MEM, 0, 0x10000);
    dmac_setup(0x08, 0x18);
    poke32(0x1000, 0x00002000);   /* MAR */
    poke16(0x1004, 0x0001);       /* MTC */
    DMA[0].BAR = 0x1000;
    DMA[0].BTC = 1;
    DMA[0].DAR = 0x3000;
    DMA_Write(0xe84007, 0x80);
    CHECK(DMA[0].CER == 0x00 && (DMA[0].CSR & 0x80), "dmac: a valid first descriptor runs to completion");
}

int main(void)
{
    MEM = calloc(1, 0xc00000);
    C68k_Init(&C68K, int_ack);
    C68k_Set_ReadB(&C68K, rb);
    C68k_Set_ReadW(&C68K, rw);
    C68k_Set_WriteB(&C68K, wb);
    C68k_Set_WriteW(&C68K, ww);
    C68k_Set_Fetch(&C68K, 0x000000, 0x00ffff, (pointer)MEM);

    test_predicate();
    test_cpu();
    test_abort();
    test_dma();
    test_dmac();

    if (failures) {
        printf("%d test(s) failed\n", failures);
        return 1;
    }
    printf("all tests passed\n");
    return 0;
}
