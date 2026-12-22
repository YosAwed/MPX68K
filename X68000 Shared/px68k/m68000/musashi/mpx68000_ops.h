/* MC68000 flag behavior shared with MPX68K's corrected C68K implementation.
 * Musashi stores inverted Z, N/V in bit 7, and X/C in bit 8. */
static inline uint mpx_bcd(uint dst, uint src, int subtract)
{
    int x = XFLAG_AS_1();
    int operand = (src & 255) + x;
    int low = (src & 15) + x;
    int raw = (int)(dst & 255) + (subtract ? -operand : operand);
    int result = raw;
    int carry;
    if (subtract) {
        if ((int)(dst & 15) < low) result -= 6;
        carry = result < 0;
        if (carry && raw < 0) result -= 96;
    } else {
        if ((int)(dst & 15) + low >= 10) result += 6;
        carry = result >= 160;
        if (carry) result += 96;
    }
    result &= 255;
    FLAG_X = FLAG_C = carry << 8;
    FLAG_Z |= result;
    FLAG_N = result & 128;
    FLAG_V = (raw ^ result) & ((result - raw) ^ result) & 128;
    return result;
}

/* MC68000 operand-dependent timing, following Jorge Cwik's 68000
 * DIVU/DIVS measurements. The opcode table also includes EA cycles,
 * so replace only its 140/158 clock register component. */
static inline int mpx_divu_clocks(uint dividend, uint divisor)
{
    uint threshold = divisor << 16;
    if (dividend >= threshold) return 10;

    int clocks = 76;
    for (int bit = 15; bit > 0; --bit) {
        uint carry = dividend >> 31;
        dividend <<= 1;
        if (carry || dividend >= threshold) {
            dividend -= threshold;
            if (!carry) clocks += 2;
        } else {
            clocks += 4;
        }
    }
    return clocks;
}

static inline int mpx_divs_clocks(sint64 dividend, int divisor, sint64 quotient)
{
    uint magnitude = (uint)(quotient < 0 ? -quotient : quotient);
    int sign_cost = dividend < 0 ? 2 : 0;
    /* Only absolute overflow terminates the division early. */
    if (magnitude >= 65536) return 16 + sign_cost;
    int clocks = 122 + sign_cost;
    if (divisor > 0) clocks += dividend < 0 ? 2 : -2;
    for (uint mask = 0x8000; mask > 1; mask >>= 1)
        if (!(magnitude & mask)) clocks += 2;
    return clocks;
}

static inline void mpx_divide(uint *dst, int divisor, int is_signed)
{
    uint x = *dst;
    FLAG_C = CFLAG_CLEAR;
    if (!divisor) {
        if (is_signed) {
            FLAG_N = NFLAG_CLEAR;
            FLAG_Z = ZFLAG_SET;
            if (x == 0x8000) FLAG_V ^= VFLAG_SET;
            else if (x < 0x7fffffff || x == 0x80000000) FLAG_V = VFLAG_SET;
        } else {
            FLAG_N = NFLAG_32(x);
            FLAG_Z = x >> 16;
            FLAG_V = VFLAG_SET;
        }
        /* The trap replaces the instruction cost, but the divisor has
         * already been fetched. Retain its effective address cost. */
        USE_CYCLES(CYC_INSTRUCTION[REG_IR] - (is_signed ? 158 : 140));
        m68ki_exception_trap(EXCEPTION_ZERO_DIVIDE);
        return;
    }

    /* Widen first so INT32_MIN / -1 is defined. */
    sint64 dividend = is_signed ? (sint64)MAKE_INT_32(x) : (sint64)x;
    sint64 quotient = dividend / divisor;
    if (is_signed) {
        USE_CYCLES(mpx_divs_clocks(dividend, divisor, quotient) - 158);
    } else {
        USE_CYCLES(mpx_divu_clocks(x, (uint)divisor) - 140);
    }
    uint q = (uint)quotient;
    if (is_signed ? (quotient < -32768 || quotient > 32767) : quotient > 65535) {
        FLAG_V = VFLAG_SET;
        if (is_signed) {
            uint n = q & 0xffff0080;
            uint z = q & 0xffff00ff;
            FLAG_N = (x == 0x80000000 || n == 0x80 || n == 0xffff0080) << 7;
            FLAG_Z = !(q == 0x8000 || ((z == 0 || z == 0xffff0000) && (q & 0xff00)));
        } else {
            FLAG_N = NFLAG_32(x);
            FLAG_Z = ZFLAG_CLEAR;
        }
        return;
    }
    FLAG_V = VFLAG_CLEAR;
    FLAG_N = NFLAG_16(q);
    FLAG_Z = q & 0xffff;
    *dst = ((uint)(dividend % divisor) << 16) | (q & 0xffff);
}
