/*  Copyright 2003-2004 Stephane Dallongeville

    This file is part of Yabause.

    Yabause is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    Yabause is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Yabause; if not, write to the Free Software
    Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301  USA
*/

/*! \file c68kexec.c
    \brief C68K emulation execution and instruction functions.
*/

#include "core.h"
#include "c68k.h"

// #define TRACE_WITH_Q68  // Define to use Q68 tracing code to trace insns
                           // (requires Q68 built in, of course)

#ifdef NEOCD_HLE
void    cdrom_load_files(void);
void    neogeo_cdda_control(void);
void    neogeo_prio_switch(void);
void    neogeo_upload(void);
#endif

// exception cycle table (taken from musashi core)
static const s32 c68k_exception_cycle_table[256] =
{
	  4, //  0: Reset - Initial Stack Pointer
	  4, //  1: Reset - Initial Program Counter
	 50, //  2: Bus Error
	 50, //  3: Address Error
	 34, //  4: Illegal Instruction
	 38, //  5: Divide by Zero
	 40, //  6: CHK
	 34, //  7: TRAPV
	 34, //  8: Privilege Violation
	 34, //  9: Trace
	  4, // 10:
	  4, // 11:
	  4, // 12: RESERVED
	  4, // 13: Coprocessor Protocol Violation
	  4, // 14: Format Error
	 44, // 15: Uninitialized Interrupt
	  4, // 16: RESERVED
	  4, // 17: RESERVED
	  4, // 18: RESERVED
	  4, // 19: RESERVED
	  4, // 20: RESERVED
	  4, // 21: RESERVED
	  4, // 22: RESERVED
	  4, // 23: RESERVED
	 44, // 24: Spurious Interrupt
	 44, // 25: Level 1 Interrupt Autovector
	 44, // 26: Level 2 Interrupt Autovector
	 44, // 27: Level 3 Interrupt Autovector
	 44, // 28: Level 4 Interrupt Autovector
	 44, // 29: Level 5 Interrupt Autovector
	 44, // 30: Level 6 Interrupt Autovector
	 44, // 31: Level 7 Interrupt Autovector
	 34, // 32: TRAP #0
	 34, // 33: TRAP #1
	 34, // 34: TRAP #2
	 34, // 35: TRAP #3
	 34, // 36: TRAP #4
	 34, // 37: TRAP #5
	 34, // 38: TRAP #6
	 34, // 39: TRAP #7
	 34, // 40: TRAP #8
	 34, // 41: TRAP #9
	 34, // 42: TRAP #10
	 34, // 43: TRAP #11
	 34, // 44: TRAP #12
	 34, // 45: TRAP #13
	 34, // 46: TRAP #14
	 34, // 47: TRAP #15
	  4, // 48: FP Branch or Set on Unknown Condition
	  4, // 49: FP Inexact Result
	  4, // 50: FP Divide by Zero
	  4, // 51: FP Underflow
	  4, // 52: FP Operand Error
	  4, // 53: FP Overflow
	  4, // 54: FP Signaling NAN
	  4, // 55: FP Unimplemented Data Type
	  4, // 56: MMU Configuration Error
	  4, // 57: MMU Illegal Operation Error
	  4, // 58: MMU Access Level Violation Error
	  4, // 59: RESERVED
	  4, // 60: RESERVED
	  4, // 61: RESERVED
	  4, // 62: RESERVED
	  4, // 63: RESERVED
	     // 64-255: User Defined
	  4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
	  4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
	  4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
	  4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
	  4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
	  4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4
};

// global variable
///////////////////

#ifndef C68K_GEN

#ifndef C68K_NO_JUMP_TABLE
#ifndef C68K_CONST_JUMP_TABLE
static void *JumpTable[0x10000];
#endif
#endif

static u32 C68k_Initialised = 0;

#endif  // C68K_GEN

#ifdef NEOCD_HLE
extern int img_display;
#endif

// include macro file
//////////////////////

#include "c68kmac.inc"

#ifndef C68K_GEN
# ifdef TRACE_WITH_Q68
#include "../q68/q68.h"
static c68k_struc *TRACE_CPU;
static uint32_t readw(uint32_t address) {
    return TRACE_CPU->Read_Word(address);
}
/* Make our own version of the structure to avoid the overhead of dozens of
 * function calls every instruction */
static struct {
    u32 D[8], A[8], PC, SR, USP, SSP, dummy[7];
    void *readb, *readw, *writeb, *writew;
} state = {.readw = readw};
void TRACE(int PC,c68k_struc *CPU,int Opcode,int CCnt) {
    static FILE *f;
    if (!f) f = fopen("c68k.log", "w");
    TRACE_CPU = CPU;
    memcpy(state.D, CPU->D, 16*4);
    state.PC = PC - 2 - CPU->BasePC;
    state.SR = GET_SR;
    if (f) q68_trace((Q68State *)&state, f,
                     CPU->CycleToDo - CCnt, CPU->CycleToDo);
}
# endif  // TRACE_WITH_Q68
#endif  // !C68K_GEN

// BCD and divide flags follow the MC68000 as XEiJ (MC68000.java) and its
// instructiontest.x measure it, including inputs that are not valid BCD.
// V and N are undefined in the manual but deterministic on the chip:
// N is bit 7 of the result, V is the overflow of adding the correction.

static u32 c68k_bcd_finish(c68k_struc *CPU, s32 t, s32 z, int carry)
{
    s32 a;
    CPU->flag_X = CPU->flag_C = carry ? C68K_SR_C : 0;
    z &= 0xFF;
    a = z - t;
    CPU->flag_notZ |= z;
    CPU->flag_N = z;
    CPU->flag_V = (((t ^ z) & (a ^ z)) & 0x80) ? C68K_SR_V : 0;
    return z;
}

static u32 c68k_abcd(c68k_struc *CPU, u32 dst, u32 src)
{
    s32 x = (CPU->flag_X >> C68K_SR_X_SFT) & 1;
    s32 t = (s32)(dst & 0xFF) + (s32)(src & 0xFF) + x;
    s32 z = t;
    int carry;
    if ((s32)(dst & 0x0F) + (s32)(src & 0x0F) + x >= 0x0A) z += 0x10 - 0x0A;
    carry = z >= 0xA0;
    if (carry) z += 0x100 - 0xA0;
    return c68k_bcd_finish(CPU, t, z, carry);
}

static u32 c68k_sbcd(c68k_struc *CPU, u32 dst, u32 src)
{
    s32 x = (CPU->flag_X >> C68K_SR_X_SFT) & 1;
    s32 t = (s32)(dst & 0xFF) - (s32)(src & 0xFF) - x;
    s32 z = t;
    int borrow;
    if ((s32)(dst & 0x0F) - (s32)(src & 0x0F) - x < 0) z -= 0x10 - 0x0A;
    borrow = z < 0;
    if (borrow && t < 0) z -= 0x100 - 0xA0;
    return c68k_bcd_finish(CPU, t, z, borrow);
}

// Dq is unchanged on divide by zero; the CCR it leaves is pushed with the trap.
static void c68k_divu_zero_flags(c68k_struc *CPU, u32 x)
{
    CPU->flag_N = (x >> 24) & C68K_SR_N;
    CPU->flag_notZ = x >> 16;
    CPU->flag_V = C68K_SR_V;
    CPU->flag_C = 0;
}

static void c68k_divu_overflow_flags(c68k_struc *CPU, u32 x)
{
    CPU->flag_N = (x >> 24) & C68K_SR_N;
    CPU->flag_notZ = 1;
    CPU->flag_V = C68K_SR_V;
    CPU->flag_C = 0;
}

static void c68k_divs_zero_flags(c68k_struc *CPU, u32 x)
{
    CPU->flag_N = 0;
    CPU->flag_notZ = 0;
    if (x == 0x00008000) CPU->flag_V = (CPU->flag_V & C68K_SR_V) ^ C68K_SR_V;
    else if (((s32)x >= 0 && x != 0x7FFFFFFF) || x == 0x80000000) CPU->flag_V = C68K_SR_V;
    else CPU->flag_V &= C68K_SR_V;
    CPU->flag_C = 0;
}

// q is the full quotient that did not fit in a word.
static void c68k_divs_overflow_flags(c68k_struc *CPU, u32 x, u32 q)
{
    int n = x == 0x80000000 || (q & 0xFFFF0080) == 0x00000080 || (q & 0xFFFF0080) == 0xFFFF0080;
    int z = q == 0x00008000 ||
            (((q & 0xFFFF00FF) == 0x00000000 || (q & 0xFFFF00FF) == 0xFFFF0000) && (q & 0x0000FF00));
    CPU->flag_N = n ? C68K_SR_N : 0;
    CPU->flag_notZ = !z;
    CPU->flag_V = C68K_SR_V;
    CPU->flag_C = 0;
}

// main exec function
//////////////////////

s32 FASTCALL C68k_Exec(c68k_struc *cpu, s32 cycle)
{
#ifndef C68K_GEN
#if 0
    register c68k_struc *CPU asm ("ebx");
    register pointer PC asm ("esi");
    register s32 CCnt asm ("edi");
//    register u32 Opcode asm ("edi");
//    c68k_struc *CPU;
//    u32 PC;
//    s32 CCnt;
    u32 Opcode;
#else
//    register c68k_struc *CPU asm ("r10");
//    register u32 PC asm ("r11");
//    register s32 CCnt asm ("r12");
//    register u32 Opcode asm ("r13");
    c68k_struc *CPU;
    pointer PC;
    s32 CCnt;
    u32 Opcode;
#endif
#endif

#ifndef C68K_GEN

#ifndef C68K_NO_JUMP_TABLE
#ifdef C68K_CONST_JUMP_TABLE
    #include "c68k_ini.inc"
#endif
#else
    C68k_Initialised = 1;
#endif

    CPU = cpu;
    PC = CPU->PC;

    if (CPU->Status & (C68K_RUNNING | C68K_DISABLE | C68K_FAULTED))
    {
#ifndef C68K_NO_JUMP_TABLE
#ifndef C68K_CONST_JUMP_TABLE
        if (!C68k_Initialised) goto C68k_Init;
#endif
#endif
        return (CPU->Status | 0x80000000);
    }

    if (cycle <= 0) return -cycle;
    
    if (CPU->DoubleFault) return cycle;

    CPU->CycleToDo = CCnt = cycle;

#ifndef C68K_DEBUG
    CHECK_INT
#else
    {
        s32 line, vect;

        line = CPU->IRQLine;

        if ((line == 7) || (line > (s32)CPU->flag_I))
        {
            PRE_IO

            /* get vector */
            CPU->IRQLine = 0;
            vect = CPU->Interrupt_CallBack(line);
            if (vect == C68K_INT_ACK_AUTOVECTOR)
                vect = C68K_INTERRUPT_AUTOVECTOR_EX + (line & 7);

            /* adjust CCnt */
            CCnt -= c68k_exception_cycle_table[vect];

            /* swap A7 and USP */
            if (!CPU->flag_S)
            {
                u32 tmpSP;

                tmpSP = CPU->USP;
                CPU->USP = CPU->A[7];
                CPU->A[7] = tmpSP;
            }

            /* push PC and SR */
            PUSH_32_F((u32)(PC - CPU->BasePC))
            PUSH_16_F(GET_SR)

            /* adjust SR */
            CPU->flag_S = C68K_SR_S;
            CPU->flag_I = line;

            /* fetch new PC */
            READ_LONG_F(vect * 4, PC)
            SET_PC(PC)

            POST_IO
        }
    }
#endif

    if (CPU->Status & (C68K_HALTED | C68K_WAITING)) return CPU->CycleToDo;

    // Code that runs straight on past the end of a mapped area only moves to
    // what follows it (or takes the bus error) here. Until then it can read a
    // time slice's worth beyond the buffer, so the buffer needs some padding.
    SET_PC(PC - CPU->BasePC)

    CPU->CycleSup = 0;
    CPU->Status |= C68K_RUNNING;

#ifndef C68K_DEBUG
    NEXT
#else
#ifdef C68K_NO_JUMP_TABLE
    NEXT
#else
    Opcode = FETCH_WORD;
    PC += 2;
    goto *JumpTable[Opcode];
#endif
#endif

#ifdef C68K_NO_JUMP_TABLE
SwitchTable:
    switch(Opcode)
    {
#endif
    #include "c68k_op0.inc"
    #include "c68k_op1.inc"
    #include "c68k_op2.inc"
    #include "c68k_op3.inc"
    #include "c68k_op4.inc"
    #include "c68k_op5.inc"
    #include "c68k_op6.inc"
    #include "c68k_op7.inc"
    #include "c68k_op8.inc"
    #include "c68k_op9.inc"
    #include "c68k_opA.inc"
    #include "c68k_opB.inc"
    #include "c68k_opC.inc"
    #include "c68k_opD.inc"
    #include "c68k_opE.inc"
    #include "c68k_opF.inc"
#ifdef C68K_NO_JUMP_TABLE
    default:
        // No case above means it is not a 68000 instruction (MOVEC, MOVE from
        // CCR, BKPT...). The 68000 takes the illegal instruction exception, and
        // IPL ROMs tell a 68000 from a 68010 by it (XEiJ IPLROM 1.6 tries MOVEC).
        Opcode = 0x4AFC;
        goto SwitchTable;
    }
#endif

C68k_Exec_End:
    if (CPU->BusError)
    {
        // Bus error (group 0 exception). The 68000 abandons the instruction
        // part way; here it has already finished with whatever the handler
        // returned, which is enough for programs that hook the vector to find
        // out whether a board is there. The frame is the 68000's: status word,
        // access address, instruction register, SR, PC.
        const u32 oldSR = GET_SR;
        // Function code: program space for the program counter, else supervisor data.
        const u32 function = (CPU->BusError == C68K_FETCH_FAULT) ? (CPU->flag_S ? 6 : 2) : 5;

        CPU->BusError = 0;
        if (!CPU->flag_S)
        {
            u32 tmpSP;

            tmpSP = CPU->USP;
            CPU->USP = CPU->A[7];
            CPU->A[7] = tmpSP;
        }
        CPU->flag_S = C68K_SR_S;

        PRE_IO
        PUSH_32_F((u32)(PC - CPU->BasePC))
        PUSH_16_F(oldSR)
        PUSH_16_F(Opcode)
        PUSH_32_F(CPU->BusErrorAddr)
        PUSH_16_F((Opcode & 0xFFE0) | 0x10 | function)  // read
        READ_LONG_F(C68K_BUS_ERROR_EX * 4, PC)
        SET_PC(PC)
        POST_IO
        CPU->BusError = 0;                      // the frame itself is not allowed to fault
        CCnt -= 50;
        if (PC == (pointer)C68k_Fetch_Trap)
        {
            // A bus error while taking a bus error: the 68000 halts until it
            // is reset. Going on would push frames down through all of memory
            // and the I/O registers.
            CPU->DoubleFault = 1;
            CCnt = 0;
            goto C68k_Exec_Really_End;
        }
    }
    CHECK_INT
    if ((CCnt += CPU->CycleSup) > 0)
    {
        CPU->CycleSup = 0;
        NEXT;
    }

C68k_Exec_Really_End:
    CPU->Status &= ~C68K_RUNNING;
    CPU->PC = PC;
    
    return (CPU->CycleToDo - CCnt);

#ifndef C68K_CONST_JUMP_TABLE
#ifndef C68K_NO_JUMP_TABLE
C68k_Init:
    {
        u32 i, j;

        #include "c68k_ini.inc"
        
        C68k_Initialised = 1;
    }
    
    return 0;
#endif
#endif
#else
    return 0;
#endif
}

