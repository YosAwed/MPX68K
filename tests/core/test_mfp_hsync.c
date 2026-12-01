/* Host-side tests for the MFP GPIP horizontal-sync input. */
#include <stdio.h>

#include "common.h"
#include "crtc.h"
#include "irqh.h"
#include "keyboard.h"
#include "mfp.h"
#include "winx68k.h"

/* ---- minimal link dependencies for mfp.c ---- */
BYTE CRTC_Regs[48];
WORD CRTC_VSTART = 0;
WORD CRTC_VEND = 0;
WORD CRTC_IntLine = 0;
WORD VLINE_TOTAL = 0;
DWORD VLINE = 0;
DWORD vline = 0;
int HSYNC_CLK = 1000;
int hclk_line = 0;

BYTE traceflag = 0;

void Error(const char *message) { (void)message; }
void IRQH_IRQCallBack(BYTE irq) { (void)irq; }
void IRQH_Int(BYTE irq, void *handler) { (void)irq; (void)handler; }

static int failures = 0;

#define CHECK(cond, name) do { \
    if (cond) { \
        printf("PASS: %s\n", name); \
    } else { \
        printf("FAIL: %s (%s:%d)\n", name, __FILE__, __LINE__); \
        failures++; \
    } \
} while (0)

static int hsync_level_at(int position)
{
    hclk_line = position;
    return (MFP_Read(0xe88001) >> 7) & 1;
}

/* What Keyboard_Int() does when it hands the next byte to the MFP. */
static void deliver_key(BYTE code)
{
    LastKey = code;
    KeyIntFlag = 1;
}

static int rsr_buffer_full(void)
{
    return (MFP_Read(0xe8802b) >> 7) & 1;
}

static void test_rsr_buffer_full(void)
{
    KeyBufRP = KeyBufWP = 0;
    KeyIntFlag = 0;
    CHECK(rsr_buffer_full() == 0, "RSR BF: clear while nothing was received");

    deliver_key(0x21);
    CHECK(rsr_buffer_full() == 1, "RSR BF: set while a byte waits in UDR");
    CHECK(MFP_Read(0xe8802f) == 0x21, "UDR: returns the received byte");
    CHECK(rsr_buffer_full() == 0, "RSR BF: clear after UDR is read");

    /* Two more keys queued; the first is handed over, one stays queued. */
    KeyBuf[0] = 0x22; KeyBuf[1] = 0x23; KeyBufWP = 2;
    deliver_key(KeyBuf[KeyBufRP++]);
    CHECK(rsr_buffer_full() == 1, "RSR BF: set while a byte waits, with more queued");
}

static void test_keyboard_led_commands(void)
{
    Keyboard_Init();
    CHECK(Keyboard_GetLEDState() == 0, "keyboard LEDs start off");
    int patterns_match = 1;
    for (int mask = 0; mask < 128; mask++) {
        MFP_Write(0xe8802f, (BYTE)(0x80 | (~mask & 0x7f)));
        if (Keyboard_GetLEDState() != mask) patterns_match = 0;
    }
    CHECK(patterns_match, "UDR: all 128 guest LED patterns decode active-low bits");

    MFP_Write(0xe8802f, 0xf6); /* Kana and CAPS on. */
    MFP_Write(0xe8802f, 0xf6); /* A state assignment, never a local toggle. */
    CHECK(Keyboard_GetLEDState() == 0x09, "repeated LED commands preserve the pattern");
    for (int command = 0; command < 128; command++) {
        MFP_Write(0xe8802f, (BYTE)command);
    }
    CHECK(Keyboard_GetLEDState() == 0x09, "non-LED commands preserve LEDs");
    Keyboard_SendScanCode(0x5a, 1);
    Keyboard_SendScanCode(0x5a, 0);
    CHECK(Keyboard_GetLEDState() == 0x09, "key make/break does not toggle guest LEDs");
    CHECK(!Keyboard_IsScanCodePressed(0x5a), "Kana LED can stay on after key release");

    Keyboard_Int();
    CHECK(MFP_Read(0xe8802f) == 0x5a, "LED commands do not replace incoming scan codes");
    Keyboard_Int();
    CHECK(MFP_Read(0xe8802f) == 0xda, "Kana break is delivered normally");
    CHECK(KeyBufRP == KeyBufWP, "LED commands never enter the input queue");
    MFP_Write(0xe8802f, 0xff);
    CHECK(Keyboard_GetLEDState() == 0, "guest command switches all LEDs off");
    MFP_Write(0xe8802f, 0x80);
    Keyboard_Init();
    CHECK(Keyboard_GetLEDState() == 0, "keyboard initialization clears LEDs");
}

int main(void)
{
    MFP_Init();

    /* 100 columns per raster, with a 10-column sync pulse. R02/R03 define
     * a different display window and must not affect the GPIP7 pulse. */
    CRTC_Regs[1] = 99;  /* R00: total is R00+1 = 100 columns */
    CRTC_Regs[3] = 9;   /* R01: sync is R01+1 = 10 columns */
    CRTC_Regs[5] = 19;  /* R02: back porch ends at column 19 */
    CRTC_Regs[7] = 79;  /* R03: display ends at column 79 */

    CHECK(hsync_level_at(0) == 1, "GPIP7 rises at raster start");
    CHECK(hsync_level_at(99) == 1, "GPIP7 stays high through sync pulse");
    CHECK(hsync_level_at(100) == 0, "GPIP7 falls after R01+1 columns");
    CHECK(hsync_level_at(500) == 0, "GPIP7 stays low during display window");
    CHECK(hsync_level_at(999) == 0, "GPIP7 stays low through front porch");

    test_rsr_buffer_full();
    test_keyboard_led_commands();

    if (failures != 0) {
        printf("%d test(s) failed\n", failures);
        return 1;
    }
    printf("all tests passed\n");
    return 0;
}
