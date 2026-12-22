/* Run the original C68K fixtures against either core without changing the
 * programs, memory layout, step budgets or expected results. */
#ifndef HAVE_MUSASHI
#include "c68k/c68k.h"
#else
#include "../../X68000 Shared/px68k/m68000/m68000.h"
#include "musashi/m68k.h"
#include <stdlib.h>

typedef unsigned int u32;
typedef int s32;
#define C68K_INT_ACK_AUTOVECTOR M68K_INT_ACK_AUTOVECTOR

static void reset_fixture(void)
{
    static void *initial;
    if (!initial) {
        m68000_init();
        initial = malloc(m68k_context_size());
        if (!initial) abort();
        m68k_get_context(initial);
    }
    m68k_set_context(initial);
}

int my_irqh_callback(int level) { (void)level; return M68K_INT_ACK_AUTOVECTOR; }
#ifndef TEST_DEVICE_MEMORY
static u32 (*read8)(u32), (*read16)(u32);
static void (*write8)(u32, u32), (*write16)(u32, u32);
static int writing;
BYTE cpu_readmem24(DWORD a) { return read8(a); }
WORD cpu_readmem24_word(DWORD a) { return read16(a); }
void cpu_writemem24(DWORD a, BYTE v) { writing = 1; write8(a, v); writing = 0; }
void cpu_writemem24_word(DWORD a, WORD v) { writing = 1; write16(a, v); writing = 0; }
#define C68k_Bus_Error(cpu,a) m68000_bus_error(a, writing)
#define C68k_Set_ReadB(cpu,f) (read8 = f)
#define C68k_Set_ReadW(cpu,f) (read16 = f)
#define C68k_Set_WriteB(cpu,f) (write8 = f)
#define C68k_Set_WriteW(cpu,f) (write16 = f)
#else
#define C68k_Set_ReadB(cpu,f) ((void)(f))
#define C68k_Set_ReadW(cpu,f) ((void)(f))
#define C68k_Set_WriteB(cpu,f) ((void)(f))
#define C68k_Set_WriteW(cpu,f) ((void)(f))
#endif
#define C68k_Set_Fetch(cpu,start,end,ptr) ((void)0)
#define C68k_Init(cpu,ack) do { reset_fixture(); m68000_set_irq_callback(ack); } while (0)
#define C68k_Reset(cpu) m68000_reset()
#define C68k_Exec(cpu,n) m68000_execute(n)
#define C68k_Get_PC(cpu) m68000_get_reg(M68K_PC)
#define C68k_Get_SR(cpu) m68000_get_reg(M68K_SR)
#define C68k_Get_AReg(cpu,n) m68000_get_reg(M68K_A0 + (n))
#define C68k_Get_DReg(cpu,n) m68000_get_reg(M68K_D0 + (n))
#define C68k_Set_PC(cpu,v) m68000_set_reg(M68K_PC, v)
#define C68k_Set_SR(cpu,v) m68000_set_reg(M68K_SR, v)
#define C68k_Set_USP(cpu,v) m68000_set_reg(M68K_USP, v)
#define C68k_Set_AReg(cpu,n,v) m68000_set_reg(M68K_A0 + (n), v)
#define C68k_Set_DReg(cpu,n,v) m68000_set_reg(M68K_D0 + (n), v)
#endif
