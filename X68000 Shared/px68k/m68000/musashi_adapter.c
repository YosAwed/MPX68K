#include "m68000.h"
#include "../x68k/x68kmemory.h"
#include "musashi/m68k.h"

int m68000_ICountBk;
int ICount;
extern int my_irqh_callback(int level);

void m68000_init(void)
{
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_set_int_ack_callback(my_irqh_callback);
}

void m68000_reset(void) { m68k_pulse_reset(); }
void m68000_exit(void) {}
int m68000_execute(int cycles) { return m68k_execute(cycles); }
void m68000_set_irq_line(int level, int state)
{
    (void)state;
    m68k_set_irq(level & 7);
}

void m68000_set_irq_callback(int (*callback)(int))
{
    m68k_set_int_ack_callback(callback);
}

static int register_id(int reg)
{
    if (reg >= M68K_D0 && reg <= M68K_A7)
        return M68K_REG_D0 + (reg - M68K_D0);
    switch (reg) {
        case M68K_PC: return M68K_REG_PC;
        case M68K_SR: return M68K_REG_SR;
        case M68K_SP: return M68K_REG_SP;
        case M68K_USP: return M68K_REG_USP;
        case M68K_ISP:
        case M68K_MSP: return M68K_REG_ISP;
        default: return -1;
    }
}

UINT32 m68000_get_reg(int reg)
{
    int id = register_id(reg);
    return id < 0 ? 0 : m68k_get_reg(NULL, (m68k_register_t)id);
}

void m68000_set_reg(int reg, UINT32 value)
{
    int id = register_id(reg);
    if (id >= 0) m68k_set_reg((m68k_register_t)id, value);
}

unsigned int m68k_read_memory_8(unsigned int addr) { return Memory_ReadB(addr); }
unsigned int m68k_read_memory_16(unsigned int addr) { return Memory_ReadW(addr); }
unsigned int m68k_read_memory_32(unsigned int addr)
{
    unsigned int high = Memory_ReadW(addr);
    return (high << 16) | Memory_ReadW((addr + 2) & 0xffffff);
}

void m68k_write_memory_8(unsigned int addr, unsigned int value) { Memory_WriteB(addr, value); }
void m68k_write_memory_16(unsigned int addr, unsigned int value) { Memory_WriteW(addr, value); }
void m68k_write_memory_32(unsigned int addr, unsigned int value)
{
    Memory_WriteW(addr, value >> 16);
    Memory_WriteW((addr + 2) & 0xffffff, value);
}

void m68k_write_memory_32_pd(unsigned int addr, unsigned int value)
{
    Memory_WriteW((addr + 2) & 0xffffff, value);
    Memory_WriteW(addr, value >> 16);
}
