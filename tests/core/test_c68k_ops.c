/* Host-side tests for 68000 instructions the c68k core used to get wrong,
 * found with the SingleStepTests/680x0 vectors (see test_c68k_singlestep.c).
 * Expected values follow those vectors. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "test_mpu.h"

static unsigned char mem[0x10000];     /* bytes swapped in pairs, as the emulator keeps RAM */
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

static u32 FASTCALL read_byte(const u32 adr) { return mem[(adr & 0xffff) ^ 1]; }
static u32 FASTCALL read_word(const u32 adr) { return peek16(adr & 0xffff); }
static void FASTCALL write_byte(const u32 adr, u32 data) { mem[(adr & 0xffff) ^ 1] = (unsigned char)data; }
static void FASTCALL write_word(const u32 adr, u32 data) { poke16(adr & 0xffff, data); }
static s32 FASTCALL int_ack(s32 level) { (void)level; return C68K_INT_ACK_AUTOVECTOR; }

#define CODE 0x0400
#define CHK_HANDLER 0x0600
#define DIVZ_HANDLER 0x0680

/* Supervisor mode, SSP $8000, the given CCR; `op` (and an optional
 * extension word) at CODE. */
static void setup(u32 op, u32 ccr)
{
    memset(mem, 0, sizeof(mem));
    poke32(5 * 4, DIVZ_HANDLER);
    poke32(6 * 4, CHK_HANDLER);
    poke16(CODE, op);
    C68k_Init(&C68K, int_ack);
    C68k_Set_ReadB(&C68K, read_byte);
    C68k_Set_ReadW(&C68K, read_word);
    C68k_Set_WriteB(&C68K, write_byte);
    C68k_Set_WriteW(&C68K, write_word);
    C68k_Set_Fetch(&C68K, 0x000000, 0x00ffff, (pointer)mem);
    C68k_Set_SR(&C68K, 0x2700 | ccr);
    C68k_Set_AReg(&C68K, 7, 0x8000);
    C68k_Set_PC(&C68K, CODE);
}

static void step(void) { C68k_Exec(&C68K, 1); }
static u32 ccr(void) { return C68k_Get_SR(&C68K) & 0x1f; }

enum { C = 1, V = 2, Z = 4, N = 8, X = 0x10 };

#ifdef HAVE_MUSASHI
/* Run a slice from deeper in the stack than main does. Whatever it leaves
 * pointing into its own frames is stale once this returns. */
static int __attribute__((noinline)) execute_deeper(int cycles)
{
    volatile char pad[8192];
    pad[0] = pad[sizeof(pad) - 1] = 0;
    return m68000_execute(cycles) + pad[0];
}

/* Overwrite the frames execute_deeper used. */
static int __attribute__((noinline)) scrub_stack(int depth)
{
    volatile char page[4096];
    for (unsigned i = 0; i < sizeof(page); i++) page[i] = 0x55;
    return depth ? scrub_stack(depth - 1) + page[7] : 0;
}

/* Long ALU operations from a register source and ADDQ.W #,An take 8 clocks. */
static int check_register_clocks(void)
{
    static const unsigned short ops[] = {
        0xd081, 0xd089,                   /* ADD.L D1,D0 / A1,D0 */
        0x9081, 0x9089,                   /* SUB.L D1,D0 / A1,D0 */
        0xc081, 0x8081,                   /* AND.L D1,D0, OR.L D1,D0 */
        0xd1c1, 0xd1c9,                   /* ADDA.L D1,A0 / A1,A0 */
        0x91c1, 0x91c9,                   /* SUBA.L D1,A0 / A1,A0 */
        0x5248, 0x5348,                   /* ADDQ.W #1,A0, SUBQ.W #1,A0 */
    };
    for (unsigned i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        setup(ops[i], 0);
        int clocks = m68000_execute(1);
        if (clocks != 8) {
            printf("opcode %04x: %d clocks, expected 8\n", ops[i], clocks);
            return 0;
        }
    }
    return 1;
}

/* Use one-bit operations as an independent oracle for ASR D1,D0.
 * Negative operands keep shifting out ones even beyond the operand width. */
static int check_asr(unsigned size)
{
    unsigned width = 8u << size;
    u32 sign = 1u << (width - 1);
    u32 mask = sign | (sign - 1);
    setup(0xe220 | (size << 6), 0);
    for (unsigned byte = 0; byte < 256; byte++) {
        u32 input = (0xa55a0000u & ~mask) | ((mask / 255) * byte);
        for (unsigned count = 0; count < 64; count++) {
            u32 value = input & mask, carry = 0;
            for (unsigned n = 0; n < count; n++) {
                carry = value & 1;
                value = (value >> 1) | (value & sign);
            }
            u32 flags = (value & sign ? N : 0) | (!value ? Z : 0) |
                        (!count ? X : carry ? X | C : 0);
            m68000_set_reg(M68K_PC, CODE);
            m68000_set_reg(M68K_SR, 0x271f);
            m68000_set_reg(M68K_D0, input);
            m68000_set_reg(M68K_D1, count);
            int cycles = m68000_execute(1);
            if (m68000_get_reg(M68K_D0) != ((input & ~mask) | value) ||
                ccr() != flags || cycles != (int)((size == 2 ? 8 : 6) + 2 * count)) {
                printf("ASR width=%u input=%08x count=%u\n", width, input, count);
                return 0;
            }
        }
    }
    return 1;
}
#endif

int main(void)
{
    /* ---- ROXR.l Dx,Dy rotates the 33 bits X:Dy, and X/C take the last bit out ---- */
    setup(0xe8b1, X);                        /* roxr.l d4,d1 */
    C68k_Set_DReg(&C68K, 4, 63);             /* 63 mod 33 = 30 */
    C68k_Set_DReg(&C68K, 1, 0xcd1b56f7);
    step();
    CHECK(C68k_Get_DReg(&C68K, 1) == 0x68dab7bf, "roxr.l by 63: result");
    CHECK(ccr() == 0, "roxr.l by 63: X and C are the last bit out (0)");

    setup(0xe0b4, X);                        /* roxr.l d0,d4 */
    C68k_Set_DReg(&C68K, 0, 32);
    C68k_Set_DReg(&C68K, 4, 0x0e73d42d);
    step();
    CHECK(C68k_Get_DReg(&C68K, 4) == 0x1ce7a85b, "roxr.l by 32: result");
    CHECK(ccr() == 0, "roxr.l by 32: flags");

    /* ---- ROXL.l by 32 ---- */
    setup(0xe3b0, X);                        /* roxl.l d1,d0 */
    C68k_Set_DReg(&C68K, 1, 32);
    C68k_Set_DReg(&C68K, 0, 0x89abcdef);
    step();
    CHECK(C68k_Get_DReg(&C68K, 0) == 0xc4d5e6f7, "roxl.l by 32: result");
    CHECK(ccr() == (X | N | C), "roxl.l by 32: X and C are the last bit out (1)");

    /* ---- ASL.l by 32: the last bit out is bit 0 ---- */
    setup(0xe3a0, 0);                        /* asl.l d1,d0 */
    C68k_Set_DReg(&C68K, 1, 32);
    C68k_Set_DReg(&C68K, 0, 0x00000001);
    step();
    CHECK(C68k_Get_DReg(&C68K, 0) == 0, "asl.l by 32: result is 0");
    CHECK(ccr() == (X | Z | V | C), "asl.l by 32: X and C from bit 0, V for the lost bit");

    /* ---- NEGX.l with X set borrows whenever the operand is not 0 ---- */
    setup(0x4080, X);                        /* negx.l d0 */
    C68k_Set_DReg(&C68K, 0, 0xdb771402);
    step();
    CHECK(C68k_Get_DReg(&C68K, 0) == 0x2488ebfd, "negx.l: result");
    CHECK((ccr() & (X | C)) == (X | C), "negx.l: X and C set");

    setup(0x4080, X);
    C68k_Set_DReg(&C68K, 0, 0);
    step();
    CHECK(C68k_Get_DReg(&C68K, 0) == 0xffffffff, "negx.l of 0 with X: result");
    CHECK((ccr() & (X | C)) == (X | C), "negx.l of 0 with X: X and C set");

    setup(0x4080, Z);
    C68k_Set_DReg(&C68K, 0, 0);
    step();
    CHECK(ccr() == Z, "negx.l of 0 without X: no borrow, Z kept");

    /* ---- UNLK A7 loads A7 from the long at A7 ---- */
    setup(0x4e5f, 0);                        /* unlk a7 */
    poke32(0x8000, 0x2abc74cd);
    step();
    CHECK(C68k_Get_AReg(&C68K, 7) == 0x2abc74cd, "unlk a7: A7 is the long at (A7)");

    /* ---- CHK compares signed words ---- */
    setup(0x4181, 0);                        /* chk d1,d0 */
    C68k_Set_DReg(&C68K, 0, 0x4f0b);
    C68k_Set_DReg(&C68K, 1, 0x9c92);         /* a negative bound: any positive Dn is above it */
    step();
    CHECK(C68k_Get_PC(&C68K) == CHK_HANDLER, "chk above a negative bound: traps");
    CHECK((ccr() & N) == 0, "chk above the bound: N clear");

    setup(0x4181, 0);
    C68k_Set_DReg(&C68K, 0, 0x8000);         /* negative */
    C68k_Set_DReg(&C68K, 1, 0x7fff);
    step();
    CHECK(C68k_Get_PC(&C68K) == CHK_HANDLER, "chk of a negative Dn: traps");
    CHECK((ccr() & N) == N, "chk of a negative Dn: N set");

    setup(0x4181, V | C);
    C68k_Set_DReg(&C68K, 0, 0x0000);
    C68k_Set_DReg(&C68K, 1, 0x0010);
    step();
    CHECK(C68k_Get_PC(&C68K) == CODE + 2, "chk within bounds: no trap");
    CHECK(ccr() == Z, "chk: V and C cleared, Z from Dn");

    /* ---- DIVU/DIVS overflow sets V and clears C, leaving Dn ---- */
    setup(0x80c1, C);                        /* divu d1,d0 */
    C68k_Set_DReg(&C68K, 0, 0x00100000);
    C68k_Set_DReg(&C68K, 1, 1);
    step();
    CHECK(C68k_Get_DReg(&C68K, 0) == 0x00100000, "divu overflow: Dn unchanged");
    CHECK((ccr() & (V | C)) == V, "divu overflow: V set, C clear");

    setup(0x81c1, C);                        /* divs d1,d0 */
    C68k_Set_DReg(&C68K, 0, 0x00100000);
    C68k_Set_DReg(&C68K, 1, 1);
    step();
    CHECK((ccr() & (V | C)) == V, "divs overflow: V set, C clear");

    setup(0x81c1, 0);
    C68k_Set_DReg(&C68K, 0, 0x80000000);
    C68k_Set_DReg(&C68K, 1, 0xffff);         /* -1: the quotient +$80000000 overflows */
    step();
    CHECK(C68k_Get_DReg(&C68K, 0) == 0x80000000, "divs $80000000/-1: Dn unchanged");
    CHECK(ccr() == (N | V), "divs $80000000/-1: N and V set");

    /* The cases below fail XEiJ's instructiontest.x on the old core; expected
     * values follow XEiJ's MC68000 rules, which that test measures on the chip. */

    /* ---- ABCD/SBCD/NBCD on operands that are not valid BCD ---- */
    setup(0xc101, X | Z);                    /* abcd d1,d0 */
    C68k_Set_DReg(&C68K, 0, 0x8f);
    C68k_Set_DReg(&C68K, 1, 0x04);
    step();
    CHECK((C68k_Get_DReg(&C68K, 0) & 0xff) == 0x9a, "abcd $8f+$04+X: result $9a");
    CHECK(ccr() == N, "abcd $8f+$04+X: no decimal carry, Z cleared");

    setup(0x8101, Z);                        /* sbcd d1,d0 */
    C68k_Set_DReg(&C68K, 0, 0x0a);
    C68k_Set_DReg(&C68K, 1, 0x00);
    step();
    CHECK((C68k_Get_DReg(&C68K, 0) & 0xff) == 0x0a, "sbcd $0a-$00: no half borrow, no correction");
    CHECK(ccr() == 0, "sbcd $0a-$00: no borrow, Z cleared");

    setup(0x4800, X | Z);                    /* nbcd d0 */
    C68k_Set_DReg(&C68K, 0, 0x0f);
    step();
    CHECK((C68k_Get_DReg(&C68K, 0) & 0xff) == 0x8a, "nbcd $0f with X: result $8a");
    CHECK(ccr() == (X | N | C), "nbcd $0f with X: borrow");

    /* V is the overflow of adding the decimal correction, N is bit 7 */
    setup(0xc101, 0);                        /* abcd d1,d0 */
    C68k_Set_DReg(&C68K, 0, 0x79);
    C68k_Set_DReg(&C68K, 1, 0x01);
    step();
    CHECK((C68k_Get_DReg(&C68K, 0) & 0xff) == 0x80, "abcd $79+$01: result $80");
    CHECK(ccr() == (N | V), "abcd $79+$01: the correction overflows into bit 7");

    /* ---- ASL.b by 8 and ASL.w by 16: the last bit out is bit 0 ---- */
    setup(0xe320, 0);                        /* asl.b d1,d0 */
    C68k_Set_DReg(&C68K, 1, 8);
    C68k_Set_DReg(&C68K, 0, 0x01);
    step();
    CHECK((C68k_Get_DReg(&C68K, 0) & 0xff) == 0, "asl.b by 8: result is 0");
    CHECK(ccr() == (X | Z | V | C), "asl.b by 8: X and C from bit 0");

    setup(0xe360, 0);                        /* asl.w d1,d0 */
    C68k_Set_DReg(&C68K, 1, 16);
    C68k_Set_DReg(&C68K, 0, 0x0001);
    step();
    CHECK((C68k_Get_DReg(&C68K, 0) & 0xffff) == 0, "asl.w by 16: result is 0");
    CHECK(ccr() == (X | Z | V | C), "asl.w by 16: X and C from bit 0");

    /* ---- DIVU/DIVS by zero set the CCR before trapping ---- */
    setup(0x80c1, X | C);                    /* divu d1,d0 */
    C68k_Set_DReg(&C68K, 0, 0x00001234);
    C68k_Set_DReg(&C68K, 1, 0);
    step();
    CHECK(C68k_Get_PC(&C68K) == DIVZ_HANDLER, "divu by zero: traps");
    CHECK(ccr() == (X | Z | V), "divu by zero: Z from the upper word, V set, C clear");

    setup(0x81c1, N | C);                    /* divs d1,d0 */
    C68k_Set_DReg(&C68K, 0, 0x00001234);
    C68k_Set_DReg(&C68K, 1, 0);
    step();
    CHECK(C68k_Get_PC(&C68K) == DIVZ_HANDLER, "divs by zero: traps");
    CHECK(ccr() == (Z | V), "divs by zero of a positive dividend: Z and V set");

    /* ---- DIVU/DIVS overflow: N and Z as the chip leaves them ---- */
    setup(0x80c1, Z);                        /* divu d1,d0 */
    C68k_Set_DReg(&C68K, 0, 0x80000000);
    C68k_Set_DReg(&C68K, 1, 1);
    step();
    CHECK(ccr() == (N | V), "divu overflow: N from the dividend, Z clear");

    setup(0x81c1, 0);                        /* divs d1,d0 */
    C68k_Set_DReg(&C68K, 0, 0x00008080);
    C68k_Set_DReg(&C68K, 1, 1);
    step();
    CHECK(ccr() == (N | V), "divs overflow to $8080: N set");

    setup(0x81c1, 0);
    C68k_Set_DReg(&C68K, 0, 0x00008000);
    C68k_Set_DReg(&C68K, 1, 1);
    step();
    CHECK(ccr() == (Z | V), "divs overflow to $8000: Z set");

#ifdef HAVE_MUSASHI
    CHECK(check_asr(0), "ASR.b: result, flags and clocks for all counts");
    CHECK(check_asr(1), "ASR.w: result, flags and clocks for all counts");
    CHECK(check_asr(2), "ASR.l: result, flags and clocks for all counts");
    CHECK(check_register_clocks(), "long register operations and ADDQ.W/SUBQ.W to An: 8 clocks");

    setup(0x80c1, 0);
    m68000_set_reg(M68K_D0, 250901753);
    m68000_set_reg(M68K_D1, 56771);
    CHECK(m68000_execute(1) == 124, "DIVU: variable division time");
    setup(0x80c1, 0);
    m68000_set_reg(M68K_D0, 65536);
    m68000_set_reg(M68K_D1, 1);
    CHECK(m68000_execute(1) == 10, "DIVU: early overflow");
    setup(0x81c1, 0);
    m68000_set_reg(M68K_D0, 0x80000000);
    m68000_set_reg(M68K_D1, 1);
    CHECK(m68000_execute(1) == 18, "DIVS: negative absolute overflow");
    setup(0x81c1, 0);
    m68000_set_reg(M68K_D0, 32768);
    m68000_set_reg(M68K_D1, 1);
    CHECK(m68000_execute(1) == 148 && ccr() == (Z | V),
          "DIVS: signed overflow completes the division");
    setup(0x80fc, 0);                 /* DIVU #0,D0 */
    CHECK(m68000_execute(1) == 42 && peek16(0x7ffe) == CODE + 4,
          "DIVU: divide by zero includes operand fetch and saves next PC");

    setup(0x4e90, 0);                 /* JSR (A0) */
    poke32(3 * 4, 0x700);
    m68000_set_reg(M68K_A0, 0x1001);
    step();
    CHECK(m68000_get_reg(M68K_PC) == 0x700 && m68000_get_reg(M68K_A7) == 0x7ff2 &&
          peek16(0x7ff2) == 0x4e9e && peek16(0x7ff6) == 0x1001 &&
          peek16(0x7ffe) == 0xffd, "odd JSR: fault before pushing return PC");

    setup(0x2100, 0);                 /* MOVE.L D0,-(A0) */
    poke32(3 * 4, 0x700);
    m68000_set_reg(M68K_A0, 0x1003);
    m68000_set_reg(M68K_D0, 0x80000000);
    step();
    CHECK(m68000_get_reg(M68K_A0) == 0x1001 && peek16(0x7ff6) == 0x1001 &&
          peek16(0x7ffe) == CODE + 2 && (peek16(0x7ffa) & N),
          "odd MOVE.L: low-word predecrement and flags precede the fault");

    /* One instruction must stop at the exception entry, even on BSD where
     * the address-error handler returns through siglongjmp. */
    setup(0x3010, 0);                 /* MOVE.W (A0),D0 */
    poke32(3 * 4, 0x700);
    poke16(0x700, 0x7001);            /* MOVEQ #1,D0 */
    m68000_set_reg(M68K_A0, 0x1001);
    step();
    CHECK(m68000_get_reg(M68K_PC) == 0x700 && m68000_get_reg(M68K_D0) == 0,
          "address error: stop at vector 3 before executing the handler");
    CHECK(m68000_get_reg(M68K_A7) == 0x7ff2 && peek16(0x7ff2) == 0x3015 &&
          peek16(0x7ff6) == 0x1001 && peek16(0x7ff8) == 0x3010 &&
          peek16(0x7ffe) == CODE, "address error: 68000 read frame and bus PC");

    setup(0x4e71, 0);                 /* NOP */
    poke32(9 * 4, 0x700);
    m68000_set_reg(M68K_SR, 0xa700);
    step();
    CHECK(m68000_get_reg(M68K_PC) == 0x700 && m68000_get_reg(M68K_SR) == 0x2700,
          "trace: take vector 9 and clear T");
    CHECK(m68000_get_reg(M68K_A7) == 0x7ffa && peek16(0x7ffa) == 0xa700 &&
          peek16(0x7ffe) == CODE + 2, "trace: save T and next PC");

    /* Pushing the interrupt frame on an odd SSP is a double fault: the CPU
     * halts. The fault must be caught by the running slice, not by the jump
     * buffer an earlier m68k_execute left behind (this used to crash or hang). */
    setup(0x60fe, 0);                 /* BRA.S * */
    execute_deeper(200);
    m68000_set_reg(M68K_SR, 0x2000);
    m68000_set_reg(M68K_A7, 0x7001);
    m68000_set_irq_line(6, 0);
    scrub_stack(8);
    alarm(10);                        /* a hang fails the test */
    CHECK(m68000_execute(200) == 200, "interrupt on an odd SSP: the slice ends normally");
    m68000_set_irq_line(0, 0);
    poke16(CODE, 0x7001);             /* MOVEQ #1,D0 */
    m68000_execute(200);
    alarm(0);
    CHECK(m68000_get_reg(M68K_D0) == 0, "interrupt on an odd SSP: the CPU stays halted");

    setup(0x60fe, 0);                 /* BRA.S * */
    poke32(0, 0x8000);
    poke32(4, CODE);
    poke32(31 * 4, 0x700);
    poke16(0x700, 0x60fe);
    m68000_set_irq_line(7, 0);
    m68000_set_irq_line(0, 0);
    m68000_reset();
    m68000_execute(200);
    CHECK(m68000_get_reg(M68K_PC) == CODE, "reset drops an NMI that was not taken yet");
#endif

    if (failures) {
        printf("%d test(s) failed\n", failures);
        return 1;
    }
    printf("all tests passed\n");
    return 0;
}
