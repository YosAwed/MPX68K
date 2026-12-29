/*
 * The Windrv device (windrv.c) behind the real memory map, on the real 68000
 * core. The guest code is the port sequence of WindrvXM.SYS 0.27: the same
 * instructions, so a core or memory map that treats them differently shows.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "common.h"
#include "crtc_timing.h"
#include "windrv.h"
#define TEST_DEVICE_MEMORY
#include "test_mpu.h"
#ifdef HAVE_C68K
#include "../../X68000 Shared/px68k/m68000/m68000.h"
UINT32 m68000_get_reg(int reg)
{
    if (reg == M68K_PC) return C68k_Get_PC(&C68K);
    if (reg == M68K_SR) return C68k_Get_SR(&C68K);
    if (reg >= M68K_A0 && reg <= M68K_A7) return C68k_Get_AReg(&C68K, reg - M68K_A0);
    if (reg >= M68K_D0 && reg <= M68K_D7) return C68k_Get_DReg(&C68K, reg - M68K_D0);
    return 0;
}
void m68000_set_reg(int reg, UINT32 v)
{
    if (reg >= M68K_D0 && reg <= M68K_D7) C68k_Set_DReg(&C68K, reg - M68K_D0, v);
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

/* ---- the rest of the machine ---- */
BYTE CRTC_Regs[48];
BYTE *GVRAM, *TVRAM, *SCSIIPL, *SRAM;
extern BYTE *MEM;

#define RD(n) BYTE FASTCALL n(DWORD a) { (void)a; return 0xff; }
#define WR(n) void FASTCALL n(DWORD a, BYTE d) { (void)a; (void)d; }
RD(ADPCM_Read) WR(ADPCM_Write) RD(CRTC_Read) WR(CRTC_Write) RD(BG_Read) WR(BG_Write)
RD(DMA_Read) WR(DMA_Write) RD(FDC_Read) WR(FDC_Write) RD(GVRAM_Read) WR(GVRAM_Write)
RD(IOC_Read) WR(IOC_Write) RD(MFP_Read) WR(MFP_Write) RD(MIDI_Read) WR(MIDI_Write)
RD(PIA_Read) WR(PIA_Write) RD(Pal_Read) WR(Pal_Write) RD(RTC_Read) WR(RTC_Write)
RD(SASI_Read) WR(SASI_Write) RD(SCC_Read) WR(SCC_Write) RD(SRAM_Read) WR(SRAM_Write)
RD(SysPort_Read) WR(SysPort_Write) RD(TVRAM_Read) WR(TVRAM_Write) RD(VCtrl_Read) WR(VCtrl_Write)
BYTE FASTCALL OPM_Read(WORD a) { (void)a; return 0; }
void FASTCALL OPM_Write(DWORD r, BYTE v) { (void)r; (void)v; }
void p6logd(const char *fmt, ...) { (void)fmt; }
static DWORD scsi_adr;
static int scsi_reads, scsi_writes;
BYTE FASTCALL SCSI_Read(DWORD a) { scsi_adr = a; scsi_reads++; return 0x5a; }
void FASTCALL SCSI_Write(DWORD a, BYTE d) { (void)d; scsi_adr = a; scsi_writes++; }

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

static void poke8(u32 a, u32 v) { MEM[a ^ 1] = (BYTE)v; }
static void poke16(u32 a, u32 v) { poke8(a, v >> 8); poke8(a + 1, v); }
static void poke32(u32 a, u32 v) { poke16(a, v >> 16); poke16(a + 2, v); }
static u32 peek8(u32 a) { return MEM[a ^ 1]; }
static u32 peek16(u32 a) { return (peek8(a) << 8) | peek8(a + 1); }
static u32 peek32(u32 a) { return (peek16(a) << 16) | peek16(a + 2); }
static int peekstr(u32 a, const char *want)
{
    do { if (peek8(a++) != (BYTE)*want) return 0; } while (*want++);
    return 1;
}

/* ---- guest ---- */
#define REQ   0x3001        /* odd: nothing says a request is aligned */
#define NAME  0x3100
#define FILES 0x3201
#define FCB   0x3300
#define BUF   0x20001

/* WindrvXM entry */
static const u32 xm_code[] = {
    0x2a7c, 0x0000, REQ,        /* movea.l #REQ,a5        */
    0x207c, 0x00e9, 0xf001,     /* movea.l #WINXM_PORT1,a0*/
    0x51d0,                     /* @@: sf.b (a0)          */
    0x4a80,                     /*     tst.l d0           */
    0x6bfa,                     /*     bmi @b             */
    0x4a10,                     /* @@: tst.b (a0)         */
    0x67fc,                     /*     beq @b             */
    0x50d0,                     /*     st.b (a0)          */
    0x7e01, 0x60fe              /* moveq #1,d7 / bra *    */
};
/* Windrv compatible entry */
static const u32 compat_code[] = {
    0x2a7c, 0x0000, REQ,        /* movea.l #REQ,a5        */
    0x207c, 0x00e9, 0xf000,     /* movea.l #WINXM_PORT0,a0*/
    0x7000,                     /* moveq #0,d0            */
    0x102d, 0x0002,             /* move.b 2(a5),d0        */
    0x1080,                     /* move.b d0,(a0)         */
    0x1b40, 0x0003,             /* move.b d0,3(a5)        */
    0xe048,                     /* lsr.w #8,d0            */
    0x1b40, 0x0004,             /* move.b d0,4(a5)        */
    0x7e01, 0x60fe
};
static int g_compat;

static int run(const u32 *code, int n)
{
    int i;
    poke32(0, 0x8000);
    poke32(4, 0x400);
    for (i = 0; i < n; i++) poke16(0x400 + 2 * (u32)i, code[i]);
    C68k_Reset(&C68K);
    C68k_Set_DReg(&C68K, 7, 0);
    C68k_Exec(&C68K, 2000);
    return C68k_Get_DReg(&C68K, 7) == 1;
}

/* Runs a request; returns its error code, or -1 if the guest hung. */
static int request(int cmd)
{
    int ok;
    poke8(REQ, 26);
    poke8(REQ + 2, (u32)cmd);
    poke8(REQ + 3, 0xee);
    poke8(REQ + 4, 0xee);
    ok = g_compat ? run(compat_code, sizeof(compat_code) / sizeof(*compat_code))
                  : run(xm_code, sizeof(xm_code) / sizeof(*xm_code));
    return ok ? (int)(peek8(REQ + 3) | (peek8(REQ + 4) << 8)) : -1;
}

static void clear_request(void) { u32 a; for (a = REQ; a < REQ + 26; a++) poke8(a, 0); }

static void set_name(const char *path, const char *stem, const char *ext)
{
    u32 i;
    for (i = 0; i < 88; i++) poke8(NAME + i, (i >= 67 && i < 78) ? ' ' : 0);
    for (i = 0; path[i]; i++) poke8(NAME + 2 + i, path[i] == '\\' ? 0x09 : (BYTE)path[i]);
    for (i = 0; stem[i]; i++) poke8(NAME + (i < 8 ? 67 + i : 70 + i), (BYTE)stem[i]);
    for (i = 0; ext[i]; i++) poke8(NAME + 75 + i, (BYTE)ext[i]);
    poke32(REQ + 14, NAME);
}

static void test_commands(const char *mode)
{
    u32 i;
    int ok;

    printf("-- %s\n", mode);
    clear_request();
    poke8(REQ + 13, 0xff);
    poke32(REQ + 18, 0x00abcdef);
    CHECK(request(0x40) == 0 && peek8(REQ + 13) == 1, "$40 initialize: one unit");
    CHECK(peek32(REQ + 18) == 0x00abcdef, "$40 leaves the parameter pointer");

    clear_request();
    set_name("\\SUB\\", "", "");
    CHECK(request(0x41) == 0 && peek32(REQ + 18) == 0, "$41 directory exists");
    set_name("\\NONE\\", "", "");
    CHECK(request(0x41) == 0 && peek32(REQ + 18) == (u32)-3, "$41 directory missing");
    CHECK(request(0xc1) == 0 && peek32(REQ + 18) == (u32)-3, "$C1 is $41 with verify");

    for (i = 0; i < 60; i++) poke8(FILES - 1 + i, 0xcc);
    poke8(FILES, 0x20);
    set_name("\\", "????????", "???");
    poke32(REQ + 18, FILES);
    CHECK(request(0x47) == 0 && peek32(REQ + 18) == 0 && peekstr(FILES + 30, "BIG.BIN"), "$47 first file");
    CHECK(peek8(FILES + 21) == 0x20 && peek32(FILES + 26) == 200000, "$47 attribute and size");
    CHECK(peek8(FILES - 1) == 0xcc && peek8(FILES + 53) == 0xcc && peek8(FILES + 10) == 0xcc, "$47 writes only its own fields");
    poke32(REQ + 18, FILES);
    CHECK(request(0x48) == 0 && peek32(REQ + 18) == 0 && peekstr(FILES + 30, "HELLO.TXT"), "$48 next file");
    poke32(REQ + 18, FILES);
    CHECK(request(0x48) == 0 && peek32(REQ + 18) == (u32)-18 && peek16(FILES + 8) == 0xffff, "$48 no more files");
    set_name("\\", "HELLO", "TXT");
    poke32(REQ + 18, FILES);
    CHECK(request(0x47) == 0 && peek16(FILES + 8) == 0xffff, "$47 without a wildcard ends the search");

    for (i = 0; i < 96; i++) poke8(FCB + i, 0);
    set_name("\\", "BIG", "BIN");
    poke32(REQ + 22, FCB);
    CHECK(request(0x4a) == 0 && peek32(REQ + 18) == 0 && peek32(FCB + 64) == 200000, "$4A open");
    poke32(REQ + 14, BUF);
    poke32(REQ + 18, 150000);
    ok = request(0x4c) == 0 && peek32(REQ + 18) == 150000 && peek32(FCB + 6) == 150000;
    for (i = 0; ok && i < 150000; i++) ok = peek8(BUF + i) == (BYTE)(i * 7 + (i >> 8));
    CHECK(ok, "$4C read across several chunks, to an odd address");
    poke8(BUF + 50000, 0xa5);
    poke32(REQ + 18, 150000);
    CHECK(request(0x4c) == 0 && peek32(REQ + 18) == 50000 && peek8(BUF + 50000) == 0xa5, "$4C short read at the end");
    poke32(REQ + 14, 0x00ed0000);
    poke32(FCB + 6, 0);
    poke32(REQ + 18, 16);
    CHECK(request(0x4c) == 0 && peek32(REQ + 18) == (u32)-14, "$4C refuses a buffer in the I/O area");
    poke8(REQ + 13, 2);
    poke32(REQ + 18, (u32)-10);
    CHECK(request(0x4e) == 0 && peek32(REQ + 18) == 199990 && peek32(FCB + 6) == 199990, "$4E seek from the end");
    poke8(REQ + 13, 1);
    poke32(REQ + 18, 11);
    CHECK(request(0x4e) == 0 && peek32(REQ + 18) == (u32)-25 && peek32(FCB + 6) == 199990, "$4E seek past the end");
    poke32(REQ + 18, 0);
    CHECK(request(0x4f) == 0 && peek32(REQ + 18) == ((peek16(FCB + 60) << 16) | peek16(FCB + 58)) && peek32(REQ + 18), "$4F time stamp");
    CHECK(request(0x4b) == 0 && peek32(REQ + 18) == 0, "$4B close");
    CHECK(request(0x4b) == 0 && peek32(REQ + 18) == (u32)-6, "$4B close again");

    set_name("\\", "HELLO", "TXT");
    poke8(FCB + 14, 1);
    CHECK(request(0x4a) == 0x700d, "$4A write only: write protected");
    poke8(FCB + 14, 2);
    poke32(REQ + 18, 0x12345678);
    CHECK(request(0x4a) == 0x700d && peek32(REQ + 18) == 0x12345678, "$4A for writing: write protected, request kept for a retry");
    CHECK(request(0x45) == 0x700d, "$45 delete: write protected");
    CHECK(request(0x49) == 0x700d, "$49 create: write protected");
    poke8(REQ + 13, 0xff);
    CHECK(request(0x46) == 0 && peek32(REQ + 18) == 0x20, "$46 attribute");
    poke8(REQ + 13, 0x01);
    CHECK(request(0x46) == 0x700d, "$46 set attribute: write protected");

    poke32(REQ + 14, BUF);
    CHECK(request(0x50) == 0 && peek16(BUF) == 0 && peek16(BUF + 6) == 512, "$50 capacity");
    CHECK(request(0x52) == 0 && peek16(BUF) == 512 && peek8(BUF + 2) == 63 && peek8(BUF + 20) == 0xf3, "$52 DPB");
    poke8(REQ + 13, 0);
    CHECK(request(0x51) == 0 && peek8(REQ + 13) == 0x4a, "$51 drive status");
    poke16(REQ + 18, 0xffff);
    CHECK(request(0x55) == 0 && peek8(BUF) == 'W' && peek8(BUF + 7) == 'M', "$55 driver check");
    CHECK(request(0x57) == 0 && peek32(REQ + 18) == 0, "$57 media check");
    CHECK(request(0x3f) == 0x5003, "unknown command");
    poke8(REQ + 1, 1);
    CHECK(request(0x57) == 0x5001, "unknown unit");
    poke8(REQ + 1, 0);
    poke32(REQ + 14, 0x00bffff0);
    CHECK(request(0x41) == 0 && peek32(REQ + 18) == (u32)-14, "a name running out of memory is refused");
}

static char g_dir[512];
static long host_size(const char *rel)
{
    char path[600];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", g_dir, rel);
    return lstat(path, &st) == 0 ? (long)st.st_size : -1;
}

static void test_writing(void)
{
    char path[600];
    FILE *f;
    u32 i, stamp = ((21u << 9 | 3 << 5 | 4) << 16) | (5 << 11 | 6 << 5 | 7);
    int ok;

    WINDRV_SetWritable(1);
    clear_request();
    poke32(REQ + 14, BUF);
    CHECK(request(0x50) == 0 && peek16(BUF) > 0 && peek32(REQ + 18) == peek16(BUF) * 32768u, "$50 free space");
    CHECK(request(0x51) == 0 && peek8(REQ + 13) == 0x42, "$51 not write protected");

    for (i = 0; i < 96; i++) poke8(FCB + i, 0);
    set_name("\\", "MADE", "BIN");
    poke8(REQ + 13, 0x20);
    poke16(FCB + 14, 0x03a5);     /* what Human68k passes; +15 is not ours */
    poke32(REQ + 22, FCB);
    poke32(REQ + 18, 0);
    CHECK(request(0x49) == 0 && peek32(REQ + 18) == 0 && peek16(FCB + 14) == 0x03a5 && host_size("MADE.BIN") == 0, "$49 create");
    for (i = 0; i < 150000; i++) poke8(BUF + i, i * 11 + (i >> 9));
    poke32(REQ + 14, BUF);
    poke32(REQ + 18, 150000);
    CHECK(request(0xcd) == 0 && peek32(REQ + 18) == 150000 && peek32(FCB + 6) == 150000 && peek32(FCB + 64) == 150000,
          "$4D write (with verify) from an odd address");
    snprintf(path, sizeof(path), "%s/MADE.BIN", g_dir);
    f = fopen(path, "rb");
    for (ok = f != NULL, i = 0; ok && i < 150000; i++) ok = fgetc(f) == (BYTE)(i * 11 + (i >> 9));
    if (f) fclose(f);
    CHECK(ok && host_size("MADE.BIN") == 150000, "$4D contents on the host");
    poke32(REQ + 14, 0x00e80000);
    poke32(REQ + 18, 16);
    CHECK(request(0x4d) == 0 && peek32(REQ + 18) == (u32)-14, "$4D refuses to read registers");
    poke32(REQ + 14, 0x00e7fff8);
    poke32(REQ + 18, 16);
    CHECK(request(0x4d) == 0 && peek32(REQ + 18) == (u32)-14 && host_size("MADE.BIN") == 150000, "$4D checks the whole buffer first");
    poke32(FCB + 6, 1000);
    poke32(REQ + 18, 0);
    CHECK(request(0x4d) == 0 && peek32(REQ + 18) == 0 && peek32(FCB + 64) == 1000 && host_size("MADE.BIN") == 1000, "$4D size 0 truncates");
    poke32(REQ + 18, stamp);
    CHECK(request(0x4f) == 0 && peek32(REQ + 18) == 0, "$4F set time");
    poke32(REQ + 18, 0);
    CHECK(request(0x4f) == 0 && peek32(REQ + 18) == stamp, "$4F reads it back");
    request(0x4b);
    set_name("\\", "MADE", "BIN");
    poke16(FCB + 14, 0x0000);
    poke32(FCB + 6, 0);
    CHECK(request(0x4a) == 0 && peek32(REQ + 18) == 0 && ((peek16(FCB + 60) << 16) | peek16(FCB + 58)) == stamp, "$4A for reading; time survives closing");
    poke32(REQ + 14, BUF);
    poke32(REQ + 18, 4);
    CHECK(request(0x4d) == 0 && peek32(REQ + 18) == (u32)-19, "$4D not through a file opened for reading");
    request(0x4b);
    set_name("\\", "MADE", "BIN");
    poke16(FCB + 14, 0x0200);
    CHECK(request(0x4a) == 0 && peek32(REQ + 18) == 0, "$4A for reading and writing");
    poke32(FCB + 6, 1000);
    poke32(REQ + 14, BUF);
    poke32(REQ + 18, 4);
    CHECK(request(0x4d) == 0 && peek32(REQ + 18) == 4 && host_size("MADE.BIN") == 1004, "$4D appends");
    request(0x4b);
    set_name("\\", "MADE", "BIN");
    poke32(REQ + 18, 0);
    poke8(REQ + 13, 0x20);
    CHECK(request(0x49) == 0 && peek32(REQ + 18) == (u32)-80 && host_size("MADE.BIN") == 1004, "$49 _NEWFILE does not replace");
    poke32(REQ + 18, 1);
    CHECK(request(0x49) == 0 && peek32(REQ + 18) == 0 && host_size("MADE.BIN") == 0, "$49 _CREATE does");
    request(0x4b);

    poke8(REQ + 13, 0x21);
    CHECK(request(0x46) == 0 && peek32(REQ + 18) == 0x21, "$46 set attribute");
    CHECK(request(0x45) == 0 && peek32(REQ + 18) == (u32)-21, "$45 not a read-only file");
    poke8(REQ + 13, 0x20);
    CHECK(request(0x46) == 0 && peek32(REQ + 18) == 0x20, "$46 clear attribute");
    for (i = 0; i < 88; i++) poke8(NAME + 0x80 + i, peek8(NAME + i));
    poke8(NAME + 0x80 + 67, 'F');
    poke32(REQ + 18, NAME + 0x80);
    CHECK(request(0x44) == 0 && peek32(REQ + 18) == 0 && host_size("MADE.BIN") < 0 && host_size("FADE.BIN") == 0, "$44 rename");
    set_name("\\", "FADE", "BIN");
    CHECK(request(0x45) == 0 && peek32(REQ + 18) == 0 && host_size("FADE.BIN") < 0, "$45 delete");
    set_name("\\SUB\\", "DEEP", "");
    CHECK(request(0x42) == 0 && peek32(REQ + 18) == 0 && host_size("SUB/DEEP") >= 0, "$42 make directory");
    CHECK(request(0x43) == 0 && peek32(REQ + 18) == 0 && host_size("SUB/DEEP") < 0, "$43 remove directory");
    WINDRV_SetWritable(0);
}

static void test_ports(void)
{
    static const u32 identify[] = { 0x1039, 0x00e9, 0xf000, 0x7e01, 0x60fe };  /* move.b $E9F000,d0 */

    CHECK(run(identify, 5) && (C68k_Get_DReg(&C68K, 0) & 0xff) == 'Y', "port 0 reads 'Y'");
    WINDRV_ClearFolder();
    CHECK(run(identify, 5) && (C68k_Get_DReg(&C68K, 0) & 0xff) == 'X', "port 0 reads 'X' with no folder");
    clear_request();
    poke8(REQ + 13, 0xff);
    g_compat = 0;
    CHECK(request(0x40) == 0 && peek8(REQ + 13) == 0, "no folder: no units");
    set_name("\\", "HELLO", "TXT");
    poke8(REQ + 13, 0xff);
    CHECK(request(0x46) == 0x7002, "no folder: media offline");

    scsi_reads = scsi_writes = 0;
    CHECK(cpu_readmem24(0xe9f002) == 0x5a && cpu_readmem24(0xe9e001) == 0x5a && scsi_reads == 2, "neighbouring reads still reach SCSI");
    cpu_writemem24(0xe9f800, 1);
    CHECK(scsi_writes == 1 && scsi_adr == 0xe9f800, "the SCSI trap still reaches SCSI");
    dma_readmem24(0xe9f000);
    dma_writemem24(0xe9f001, 0);
    CHECK(scsi_reads == 3 && scsi_writes == 2, "DMA does not start requests");
}

/* Not through a shell: TMPDIR may contain anything. */
static void remove_tree(char *dir)
{
    char *const argv[] = { "rm", "-rf", dir, NULL };
    int status = -1;
    pid_t pid = fork();
    if (pid == 0) { execvp("rm", argv); _exit(127); }
    if (pid < 0 || waitpid(pid, &status, 0) != pid || status != 0) printf("could not remove %s\n", dir);
}

int main(void)
{
    char dir[512], path[600];
    FILE *f;
    u32 i;

    snprintf(dir, sizeof(dir), "%s/windrvdevXXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    snprintf(path, sizeof(path), "%s/HELLO.TXT", dir);
    f = fopen(path, "wb"); fputs("Hello, world!", f); fclose(f);
    snprintf(path, sizeof(path), "%s/BIG.BIN", dir);
    f = fopen(path, "wb"); for (i = 0; i < 200000; i++) fputc((BYTE)(i * 7 + (i >> 8)), f); fclose(f);
    snprintf(path, sizeof(path), "%s/SUB", dir);
    mkdir(path, 0755);

    MEM = calloc(1, 0xc00000 + 16);
    C68k_Init(&C68K, int_ack);
    C68k_Set_ReadB(&C68K, rb);
    C68k_Set_ReadW(&C68K, rw);
    C68k_Set_WriteB(&C68K, wb);
    C68k_Set_WriteW(&C68K, ww);
    C68k_Set_Fetch(&C68K, 0x000000, 0xbfffff, (uintptr_t)MEM);

    CHECK(WINDRV_SetFolder(dir) && WINDRV_IsActive(), "share a folder");
    g_compat = 0;
    snprintf(g_dir, sizeof(g_dir), "%s", dir);
    test_commands("WindrvXM");
    test_writing();
    g_compat = 1;
    test_commands("Windrv compatible");
    test_writing();
    test_ports();

    free(MEM);
    remove_tree(dir);
    printf("%s\n", failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
