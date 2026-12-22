/* MC68000 clocks spent before the failed bus cycle. The common exception
 * cost is charged by Musashi. This calculation runs only on a fault. */
static inline int mpx_ea_clocks(uint ea)
{
    switch (ea >> 3) {
        case 4: return 2;  /* predecrement */
        case 5: return 4;  /* displacement */
        case 6: return 6;  /* index */
        case 7:
            if (ea == 57) return 8; /* absolute long */
            if (ea == 59) return 6; /* PC + index */
            return 4;               /* absolute short or PC + displacement */
        default: return 0;
    }
}

static inline int mpx_fault_clocks(uint op)
{
    uint ea = op & 63;
    uint group = op >> 12;
    if ((m68ki_aerr_fc & 3) == FUNCTION_CODE_USER_PROGRAM) {
        if (group == 6) return (op & 0xff00) == 0x6100 ? 10 : 2; /* BSR / Bcc */
        /* The taken DBcc handler already applied its cycle adjustment. */
        if ((op & 0xf0f8) == 0x50c8) return 2 - CYC_DBCC_F_NOEXP;
        if (op == 0x4e75) return 8; /* RTS */
        if (op == 0x4e73 || op == 0x4e77) return 12; /* RTE / RTR */
        if ((op & 0xff80) == 0x4e80) {
            /* JMP and JSR overlap address calculation with prefetch. */
            int cost = mpx_ea_clocks(ea);
            return cost == 6 ? 6 : cost / 2;
        }
        return 0;
    }

    int transfer = (op & 0xc0) == 0x80 ? 8 : 4;
    if (group == 0) return transfer + mpx_ea_clocks(ea); /* immediate */
    if ((op & 0xfb80) == 0x4880) /* MOVEM register mask */
        return 4 + ((ea >> 3) == 4 ? 0 : mpx_ea_clocks(ea));
    if ((op & 0xf138) == 0xb108) /* CMPM */
        return (REG_DA_SAVE[8 + (ea & 7)] & 1) ? 0 : transfer;
    if ((group == 9 || group == 13) && (op & 0x138) == 0x108 &&
        (op & 0xc0) != 0xc0) /* SUBX / ADDX */
        return 2 + ((REG_DA_SAVE[8 + (ea & 7)] & 1) ? 0 : transfer);

    if ((group == 2 || group == 3) && m68ki_aerr_write_mode == MODE_WRITE) {
        /* MOVE has already read its source. A memory-to-absolute-long
         * transfer overlaps one extension word with the write. */
        uint dest = ((op >> 3) & 56) | ((op >> 9) & 7);
        int src = ea < 16 ? 0 : (group == 2 ? 8 : 4);
        if (ea >= 16 && ea < 60) {
            src += mpx_ea_clocks(ea);
            if (dest == 57) src -= 4;
        }
        return src + ((dest >> 3) == 4 ? 4 : mpx_ea_clocks(dest));
    }
    return mpx_ea_clocks(ea);
}
