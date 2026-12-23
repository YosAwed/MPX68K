/* Host-side test for the 68000 core's illegal instruction exception. Opcodes
 * that are not 68000 instructions (MOVEC, MOVE from CCR, BKPT and the like)
 * must take vector 4, the way IPL ROMs tell a 68000 from a 68010 or later.
 * Opcodes $Fxxx must take vector 11 (line F). */
#include <stdio.h>
#include <string.h>

#include "test_mpu.h"

static unsigned char mem[0x10000];     /* stored the way the emulator keeps RAM: bytes swapped in pairs */
static int failures = 0;

#define CHECK(cond, name) do { \
    if (cond) { \
        printf("PASS: %s\n", name); \
    } else { \
        printf("FAIL: %s (%s:%d)\n", name, __FILE__, __LINE__); \
        failures++; \
    } \
} while (0)

static void poke16(u32 adr, u32 v) { mem[adr ^ 1] = (unsigned char)(v >> 8); mem[(adr + 1) ^ 1] = (unsigned char)v; }
static void poke32(u32 adr, u32 v) { poke16(adr, v >> 16); poke16(adr + 2, v & 0xffff); }
static u32 peek16(u32 adr) { return (u32)(mem[adr ^ 1] << 8) | mem[(adr + 1) ^ 1]; }
static u32 peek32(u32 adr) { return (peek16(adr) << 16) | peek16(adr + 2); }

static u32 FASTCALL read_byte(const u32 adr) { return adr < sizeof(mem) ? mem[adr ^ 1] : 0xff; }
static u32 FASTCALL read_word(const u32 adr) { return adr < sizeof(mem) - 1 ? peek16(adr) : 0xffff; }
static void FASTCALL write_byte(const u32 adr, u32 data) { if (adr < sizeof(mem)) mem[adr ^ 1] = (unsigned char)data; }
static void FASTCALL write_word(const u32 adr, u32 data) { if (adr < sizeof(mem) - 1) poke16(adr, data); }
static s32 FASTCALL int_ack(s32 level) { (void)level; return C68K_INT_ACK_AUTOVECTOR; }

static void boot(void)
{
    memset(mem, 0, sizeof(mem));
    poke32(0x0000, 0x00008000);        /* initial SSP */
    poke32(0x0004, 0x00000400);        /* initial PC */
    poke32(0x0010, 0x00000600);        /* illegal instruction vector */
    poke16(0x0600, 0x60fe);            /* handler: bra.s * */
    C68k_Init(&C68K, int_ack);
    C68k_Set_ReadB(&C68K, read_byte);
    C68k_Set_ReadW(&C68K, read_word);
    C68k_Set_WriteB(&C68K, write_byte);
    C68k_Set_WriteW(&C68K, write_word);
    C68k_Set_Fetch(&C68K, 0x000000, 0x00ffff, (pointer)mem);
    C68k_Reset(&C68K);
}

static void check_trap(u32 opcode, u32 ext, u32 vector, const char *what)
{
    char name[128];

    boot();
    if (vector != 4) {
        poke32(0x0010, 0);
        poke32(vector * 4, 0x00000600);
    }
    poke16(0x0400, opcode);
    poke16(0x0402, ext);
    poke16(0x0404, 0x60fe);            /* bra.s * */
    C68k_Exec(&C68K, 200);

    snprintf(name, sizeof(name), "%s: vector %u handler runs", what, (unsigned)vector);
    CHECK(C68k_Get_PC(&C68K) == 0x0600, name);
    snprintf(name, sizeof(name), "%s: a 6-byte frame was pushed", what);
    CHECK(C68k_Get_AReg(&C68K, 7) == 0x8000 - 6, name);
    snprintf(name, sizeof(name), "%s: the frame holds the instruction's own address", what);
    CHECK(peek32(0x8000 - 4) == 0x0400, name);
}

static void check_illegal(u32 opcode, u32 ext, const char *what)
{
    check_trap(opcode, ext, 4, what);
}

int main(void)
{
    check_illegal(0x4e7b, 0x0801, "MOVEC D0,VBR");
    check_illegal(0x4e7a, 0x0801, "MOVEC VBR,D0");
    check_illegal(0x42c0, 0x4e71, "MOVE CCR,D0");
    check_illegal(0x4848, 0x4e71, "BKPT #0");

    /* MOVE16 (68040) must not copy memory on a 68000. */
    check_trap(0xf620, 0x9000, 11, "MOVE16 (A0)+,(A1)+");
    check_trap(0xf627, 0x8000, 11, "MOVE16 (A7)+,(A0)+");
    check_trap(0xff09, 0x4e71, 11, "line F ($FF09, a DOS call)");

    /* XEiJ IPLROM 1.6 sets d7 to the MPU type this way: MOVEC traps on a
     * 68000 and the handler resumes at a0 with d7 still 0. */
    boot();
    poke32(0x0010, 0x00000500);
    poke16(0x0500, 0x2e49);            /* handler: movea.l a1,a7  */
    poke16(0x0502, 0x4ed0);            /*          jmp (a0)       */
    poke16(0x0400, 0x224f);            /* movea.l a7,a1           */
    poke16(0x0402, 0x41f8);            /* lea $0420.w,a0          */
    poke16(0x0404, 0x0420);
    poke16(0x0406, 0x7e00);            /* moveq #0,d7             */
    poke16(0x0408, 0x7000);            /* moveq #0,d0             */
    poke16(0x040a, 0x4e7b);            /* movec d0,vbr            */
    poke16(0x040c, 0x0801);
    poke16(0x040e, 0x7e01);            /* moveq #1,d7             */
    poke16(0x0410, 0x7e01);            /* moveq #1,d7 (in case the MOVEC extension word runs as BTST #imm) */
    poke16(0x0412, 0x600c);            /* bra.s $0420             */
    poke16(0x0420, 0x60fe);            /* bra.s *                 */
    C68k_Exec(&C68K, 400);
    CHECK(C68k_Get_DReg(&C68K, 7) == 0, "MPU probe: reports a 68000");
    CHECK(C68k_Get_PC(&C68K) == 0x0420, "MPU probe: resumes where the handler jumps");
    CHECK(C68k_Get_AReg(&C68K, 7) == 0x8000, "MPU probe: the handler restored the stack");

    printf("\n%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
