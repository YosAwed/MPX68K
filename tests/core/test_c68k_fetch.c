/* Host-side test for the 68000 core's program counter leaving the areas code
 * can be fetched from. A runaway program used to make the core read through a
 * null pointer; the guest now gets a bus error, and halts if it can't handle
 * that either. C68K only: Musashi fetches through the memory handlers. */
#include <stdio.h>
#include <string.h>

#include "c68k/c68k.h"

#define PART_BASE 0x00ed0000           /* mapped for 16KB of its 64KB bank, like SRAM */
#define PART_SIZE 0x4000
#define FETCH_PADDING 0x1000           /* the core can read a little past the end within one slice */

static unsigned char mem[0x10000];     /* stored the way the emulator keeps RAM: bytes swapped in pairs */
static unsigned char part[PART_SIZE + FETCH_PADDING];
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
static void part16(u32 off, u32 v) { part[off ^ 1] = (unsigned char)(v >> 8); part[(off + 1) ^ 1] = (unsigned char)v; }

static u32 FASTCALL read_byte(const u32 adr) { return mem[(adr & 0xffff) ^ 1]; }
static u32 FASTCALL read_word(const u32 adr) { return peek16(adr & 0xfffe); }
static void FASTCALL write_byte(const u32 adr, u32 data) { mem[(adr & 0xffff) ^ 1] = (unsigned char)data; }
static void FASTCALL write_word(const u32 adr, u32 data) { poke16(adr & 0xfffe, data); }
static s32 FASTCALL int_ack(s32 level) { (void)level; return C68K_INT_ACK_AUTOVECTOR; }

static void boot(void)
{
    u32 i;

    memset(mem, 0, sizeof(mem));
    memset(part, 0, sizeof(part));     /* the padding stays zeroed */
    for (i = 0; i < PART_SIZE; i += 2) part16(i, 0x4e71);      /* nop */
    poke32(0x0000, 0x00008000);        /* initial SSP */
    poke32(0x0004, 0x00000400);        /* initial PC */
    poke32(0x0008, 0x00000500);        /* bus error vector */
    poke16(0x0500, 0x70ff);            /* handler: moveq #-1,d0 */
    poke16(0x0502, 0x60fe);            /*          bra.s *      */
    poke32(0x0010, 0x00000600);        /* illegal instruction vector */
    poke16(0x0600, 0x7055);            /* handler: moveq #$55,d0 */
    poke16(0x0602, 0x60fe);            /*          bra.s *      */
    C68k_Init(&C68K, int_ack);
    C68k_Set_ReadB(&C68K, read_byte);
    C68k_Set_ReadW(&C68K, read_word);
    C68k_Set_WriteB(&C68K, write_byte);
    C68k_Set_WriteW(&C68K, write_word);
    C68k_Set_Fetch(&C68K, 0x000000, 0x00ffff, (pointer)mem);
    C68k_Set_Fetch(&C68K, PART_BASE, PART_BASE + PART_SIZE - 1, (pointer)part);
    C68k_Reset(&C68K);
}

/* Runs what boot() and the caller set up; it must end in the bus error handler. */
static void check_fault(const char *what, u32 pc, u32 sp_before, u32 function)
{
    char name[128];
    u32 sp;

    C68k_Exec(&C68K, 300);
    sp = C68k_Get_AReg(&C68K, 7);
    snprintf(name, sizeof(name), "%s: the bus error handler ran", what);
    CHECK(C68k_Get_DReg(&C68K, 0) == 0xffffffff && C68k_Get_PC(&C68K) == 0x0502, name);
    snprintf(name, sizeof(name), "%s: one 14-byte frame was pushed", what);
    CHECK(sp == sp_before - 14, name);
    snprintf(name, sizeof(name), "%s: the frame holds the address jumped to", what);
    CHECK(peek32(sp + 2) == pc && peek32(sp + 10) == pc, name);
    snprintf(name, sizeof(name), "%s: the frame says it was a program read", what);
    CHECK((peek16(sp) & 0x1f) == (0x10 | function), name);
}

int main(void)
{
    s32 ran;

    boot();
    poke16(0x0400, 0x4ef9); poke32(0x0402, 0x00de6d00);        /* jmp $DE6D00 */
    check_fault("jmp", 0x00de6d00, 0x8000, 6);

    boot();
    poke16(0x0400, 0x4eb9); poke32(0x0402, 0x00de6d00);        /* jsr $DE6D00 */
    check_fault("jsr", 0x00de6d00, 0x8000 - 4, 6);
    CHECK(peek32(0x7ffc) == 0x0406, "jsr: the return address was pushed first");

    boot();
    poke16(0x0400, 0x4879); poke32(0x0402, 0x00c80000);        /* pea $C80000 */
    poke16(0x0406, 0x4e75);                                    /* rts */
    check_fault("rts", 0x00c80000, 0x8000, 6);

    boot();
    poke16(0x0400, 0x4ef9); poke32(0x0402, 0x84de6554);        /* jmp $84DE6554: the top byte is not on the bus */
    check_fault("jmp with a top byte", 0x84de6554, 0x8000, 6);

    boot();
    poke32(0x002c, 0x00de6d00);                                /* line-F vector */
    poke16(0x0400, 0xff00);
    check_fault("exception vector", 0x00de6d00, 0x8000 - 6, 6);

    boot();
    poke16(0x0400, 0x46fc); poke16(0x0402, 0x0000);            /* move #$0000,sr (to user mode) */
    poke16(0x0404, 0x4ef9); poke32(0x0406, 0x00de6d00);        /* jmp $DE6D00 */
    C68k_Set_USP(&C68K, 0x6000);
    check_fault("user mode", 0x00de6d00, 0x8000, 2);

    /* ---- a bank that is mapped in part ---- */
    boot();
    part16(PART_SIZE - 4, 0x7007);                             /* moveq #7,d0 */
    part16(PART_SIZE - 2, 0x60fe);                             /* bra.s *     */
    poke16(0x0400, 0x4ef9); poke32(0x0402, PART_BASE + PART_SIZE - 4);
    C68k_Exec(&C68K, 200);
    CHECK(C68k_Get_DReg(&C68K, 0) == 7, "partial bank: its last words run");

    boot();
    poke16(0x0400, 0x4ef9); poke32(0x0402, PART_BASE + PART_SIZE);
    check_fault("partial bank: just past the end", PART_BASE + PART_SIZE, 0x8000, 6);

    boot();
    poke16(0x0400, 0x4ef9); poke32(0x0402, PART_BASE + PART_SIZE - 2);
    C68k_Exec(&C68K, 100);                                     /* runs on over the end... */
    C68k_Exec(&C68K, 300);                                     /* ...and is caught in the next slice */
    CHECK(C68k_Get_DReg(&C68K, 0) == 0xffffffff, "partial bank: running over the end is caught");

    boot();
    part16(PART_SIZE - 4, 0x4e72); part16(PART_SIZE - 2, 0x2700);   /* stop #$2700 */
    poke16(0x0400, 0x4ef9); poke32(0x0402, PART_BASE + PART_SIZE - 4);
    C68k_Exec(&C68K, 100);
    C68k_Exec(&C68K, 100);
    CHECK(C68k_Get_PC(&C68K) == PART_BASE + PART_SIZE, "partial bank: STOP at the end keeps its PC while halted");

    /* ---- a real ILLEGAL is still one ---- */
    boot();
    poke16(0x0400, 0x4afc);
    C68k_Exec(&C68K, 200);
    CHECK(C68k_Get_DReg(&C68K, 0) == 0x55, "illegal: vector 4 handler runs");

    /* ---- the bus error handler is nowhere either: halted until reset ---- */
    boot();
    poke32(0x0008, 0x00de6d00);
    poke16(0x0400, 0x4ef9); poke32(0x0402, 0x00c80000);
    C68k_Exec(&C68K, 5000);
    CHECK(C68k_Get_AReg(&C68K, 7) == 0x8000 - 14, "double fault: one frame, not a stack full");
    ran = C68k_Exec(&C68K, 200);
    CHECK(ran == 200, "double fault: time still passes");
    poke32(0x007c, 0x00000600);                                /* level 7 autovector */
    C68k_Set_IRQ(&C68K, 7);
    C68k_Exec(&C68K, 200);
    CHECK(C68k_Get_DReg(&C68K, 0) != 0x55, "double fault: an interrupt does not wake the CPU");
    poke16(0x0400, 0x7003); poke16(0x0402, 0x60fe);            /* moveq #3,d0; bra.s * */
    C68k_Reset(&C68K);
    C68k_Exec(&C68K, 200);
    CHECK(C68k_Get_DReg(&C68K, 0) == 3, "double fault: a reset starts the CPU again");

    printf("\n%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
