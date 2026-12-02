/*
 * "Reset with OPT.1 Held" against the real MFP (mfp.c + keyboard.c), starting
 * from MFP_Init's register values rather than hand-zeroed IERA/IMRA.
 *
 * - The held make code waits until the guest itself enables the
 *   receive-buffer-full interrupt; MFP_Init already has that bit set.
 * - A manual press and release of the held key while the hold is still
 *   waiting reaches a polling guest as one make and one break.
 */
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

#define MFP_ADDR(reg) (0xe88001 + (reg) * 2)
#define OPT1 0x72
#define HOLD_TICKS 720          /* what X68000_ResetHoldingKey uses */
#define WAIT_LIMIT (4 * 60 * 10) /* RESET_HOLD_MAX_WAIT in keyboard.c */

static void machine_reset(void)
{
    MFP_Init();
    Keyboard_ResetKeys();
}

static int rx_full(void)
{
    return (MFP_Read(MFP_ADDR(MFP_RSR)) >> 7) & 1;
}

/* Runs n keyboard ticks with a guest that polls UDR instead of taking the
 * interrupt, counting the make and break codes of key it receives. */
static void poll_ticks(int n, BYTE key, int *makes, int *breaks)
{
    int i;
    for (i = 0; i < n; i++) {
        Keyboard_Int();
        if (rx_full()) {
            BYTE code = MFP_Read(MFP_ADDR(MFP_UDR));
            if (code == key) (*makes)++;
            if (code == (key | 0x80)) (*breaks)++;
        }
    }
}

int main(void)
{
    int i, makes, breaks;

    /* 1. Straight after the reset nothing is sent, although MFP_Init has
     *    already set the receive interrupt in IERA and IMRA. */
    machine_reset();
    CHECK((MFP[MFP_IERA] & 0x10) && (MFP[MFP_IMRA] & 0x10),
          "MFP_Init leaves the receive interrupt enabled");
    CHECK(!MFP_KeyRxEnabledByGuest(), "MFP_Init's values do not count as the guest's");
    Keyboard_HoldKeyAfterReset(OPT1, HOLD_TICKS);
    for (i = 0; i < 20; i++) Keyboard_Int();
    CHECK(!KeyIntFlag && LastKey != OPT1, "no make code before the guest sets up the MFP");
    CHECK(Keyboard_IsOPT1HeldThroughReset(), "the hold is still waiting");

    /* 2. The IPL's MFP table writes IERA, then IMRA, with $18: the make code
     *    goes out after that, as a pending receive interrupt. */
    MFP_Write(MFP_ADDR(MFP_IERA), 0x18);
    MFP_Write(MFP_ADDR(MFP_IMRA), 0x18);
    CHECK(MFP_KeyRxEnabledByGuest(), "guest enabled the receive interrupt");
    Keyboard_Int();
    CHECK(KeyIntFlag && LastKey == OPT1, "make code delivered after the guest's set-up");
    CHECK(MFP[MFP_IPRA] & 0x10, "receive interrupt pending");

    /* 3. A guest that disables the receive interrupt again is not ready. */
    MFP_Write(MFP_ADDR(MFP_IERA), 0x08);
    CHECK(!MFP_KeyRxEnabledByGuest(), "disabled again: not ready");

    /* 4. Manual click on OPT.1 while the hold waits, interrupts off, guest
     *    polling UDR: one make and one break in all, through the end of the
     *    wait (which sends nothing itself). */
    machine_reset();
    MFP_Write(MFP_ADDR(MFP_IERA), 0x00);
    Keyboard_HoldKeyAfterReset(OPT1, HOLD_TICKS);
    makes = breaks = 0;
    poll_ticks(10, OPT1, &makes, &breaks);
    Keyboard_SendScanCode(OPT1, 1);          /* software keyboard: press */
    poll_ticks(10, OPT1, &makes, &breaks);
    Keyboard_SendScanCode(OPT1, 0);          /* release */
    poll_ticks(WAIT_LIMIT + 10, OPT1, &makes, &breaks);
    CHECK(!Keyboard_IsOPT1HeldThroughReset(), "wait ran out");
    CHECK(makes == 1 && breaks == 1, "manual click during the wait: one make, one break");
    CHECK(!Keyboard_IsScanCodePressed(OPT1), "OPT.1 not left down");

    /* 5. The same through the host keyboard (Keyboard_KeyUp path). */
    machine_reset();
    MFP_Write(MFP_ADDR(MFP_IERA), 0x00);
    Keyboard_HoldKeyAfterReset(OPT1, HOLD_TICKS);
    makes = breaks = 0;
    Keyboard_KeyDown(0x1cc);                 /* OPT.1 via KeyTable */
    poll_ticks(10, OPT1, &makes, &breaks);
    Keyboard_KeyUp(0x1cc);
    poll_ticks(WAIT_LIMIT + 10, OPT1, &makes, &breaks);
    CHECK(makes == 1 && breaks == 1, "host key click during the wait: one make, one break");

    /* 6. Once the hold delivers, a manual release does not end it early:
     *    the hold sends the single break when it ends. */
    machine_reset();
    MFP_Write(MFP_ADDR(MFP_IERA), 0x18);
    Keyboard_HoldKeyAfterReset(OPT1, 40);
    makes = breaks = 0;
    poll_ticks(2, OPT1, &makes, &breaks);    /* hold's make goes out */
    Keyboard_SendScanCode(OPT1, 1);
    Keyboard_SendScanCode(OPT1, 0);
    poll_ticks(4, OPT1, &makes, &breaks);
    CHECK(breaks == 0 && Keyboard_IsScanCodePressed(OPT1), "no early break while the hold delivers");
    poll_ticks(60, OPT1, &makes, &breaks);
    CHECK(breaks == 1 && !Keyboard_IsScanCodePressed(OPT1), "one break when the hold ends");

    /* 7. Manual click while the receive interrupt is off, then the guest
     *    enables it and reads UDR only from its interrupt handler (never
     *    polls): the byte left unread in UDR becomes pending when the
     *    interrupt is enabled, and every queued key gets through. */
    machine_reset();
    MFP_Write(MFP_ADDR(MFP_IERA), 0x00);
    Keyboard_HoldKeyAfterReset(OPT1, HOLD_TICKS);
    Keyboard_SendScanCode(OPT1, 1);
    Keyboard_Int();                          /* manual make reaches UDR ... */
    CHECK(KeyIntFlag && !(MFP[MFP_IPRA] & 0x10), "byte in UDR, no interrupt while disabled");
    Keyboard_SendScanCode(OPT1, 0);
    MFP_Write(MFP_ADDR(MFP_IERA), 0x18);     /* ... then the guest enables it */
    MFP_Write(MFP_ADDR(MFP_IMRA), 0x18);
    CHECK(MFP[MFP_IPRA] & 0x10, "unread byte becomes pending when the interrupt is enabled");
    makes = breaks = 0;
    {
        BYTE last = 0;
        for (i = 0; i < HOLD_TICKS + 10; i++) {
            Keyboard_Int();
            if ((MFP[MFP_IPRA] & 0x10) && (MFP[MFP_IMRA] & 0x10)) {
                BYTE code;
                MFP_Write(MFP_ADDR(MFP_IPRA), (BYTE)~0x10);   /* acknowledge */
                code = MFP_Read(MFP_ADDR(MFP_UDR));          /* handler reads UDR */
                if (code == OPT1) makes++;
                if (code == (OPT1 | 0x80)) breaks++;
                last = code;
            }
        }
        CHECK(!KeyIntFlag && KeyBufRP == KeyBufWP, "interrupt-driven guest drains every key");
        CHECK(makes >= 2 && breaks == 2 && last == (OPT1 | 0x80),
              "manual make/break, then the hold's make(s) and its single break");
        CHECK(!Keyboard_IsScanCodePressed(OPT1), "OPT.1 not left down");
    }

    if (failures) {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    printf("all tests passed\n");
    return 0;
}
