/* Raw scan code input for the software keyboard, and the make/break state
 * it reads to light up keys (both its own and the host keyboard's).
 */
#include <assert.h>
#include <stdio.h>
#include "common.h"
#include "keyboard.h"
#include "mfp.h"

/* keyboard.c reaches these only from Keyboard_Int. */
BYTE LastKey;
BYTE MFP[24];                                /* only IERA/IMRA are read */
static int mfp_irqs;
void MFP_Int(int irq) { (void)irq; mfp_irqs++; }
/* Stands in for mfp.c: here the test sets IERA/IMRA itself. The real
 * guest-write tracking is covered by test_keyboard_reset_hold. */
int MFP_KeyRxEnabledByGuest(void) { return (MFP[MFP_IERA] & 0x10) && (MFP[MFP_IMRA] & 0x10); }

static BYTE pop(void)
{
    BYTE v;
    assert(KeyBufRP != KeyBufWP);
    v = KeyBuf[KeyBufRP];
    KeyBufRP = (KeyBufRP + 1) & (KeyBufSize - 1);
    return v;
}

int main(void)
{
    Keyboard_Init();

    /* Make and break codes go into the buffer as-is (break = bit 7). */
    Keyboard_SendScanCode(0x70, 1);          /* SHIFT down */
    assert(Keyboard_IsScanCodePressed(0x70));
    Keyboard_SendScanCode(0x1e, 1);          /* A down */
    Keyboard_SendScanCode(0x1e, 0);          /* A up */
    Keyboard_SendScanCode(0x70, 0);          /* SHIFT up */
    assert(!Keyboard_IsScanCodePressed(0x70));
    assert(!Keyboard_IsScanCodePressed(0x1e));
    assert(pop() == 0x70);
    assert(pop() == 0x1e);
    assert(pop() == 0x9e);
    assert(pop() == 0xf0);
    assert(KeyBufRP == KeyBufWP);

    /* Codes outside 0x01-0x7f are dropped and never reported pressed. */
    Keyboard_SendScanCode(0x00, 1);
    Keyboard_SendScanCode(0x80, 1);
    Keyboard_SendScanCode(0xff, 1);
    assert(KeyBufRP == KeyBufWP);
    assert(!Keyboard_IsScanCodePressed(0x00));
    assert(!Keyboard_IsScanCodePressed(0x80));
    assert(!Keyboard_IsScanCodePressed(0xff));

    /* Host keys go through KeyTable and update the same state:
     * index 'a' (0x61) is scan code 0x1e, 0x1e1 is the left SHIFT. */
    Keyboard_KeyDown('a');
    assert(Keyboard_IsScanCodePressed(0x1e));
    Keyboard_KeyUp('a');
    assert(!Keyboard_IsScanCodePressed(0x1e));
    Keyboard_KeyDown(0x1e1);
    assert(Keyboard_IsScanCodePressed(0x70));
    assert(pop() == 0x1e);
    assert(pop() == 0x9e);
    assert(pop() == 0x70);

    /* The state follows what was sent even when the buffer is full. */
    for (int i = 0; i < KeyBufSize; i++)
        Keyboard_SendScanCode(0x35, i & 1 ? 0 : 1);
    Keyboard_SendScanCode(0x01, 1);
    assert(Keyboard_IsScanCodePressed(0x01));

    /* Keyboard_Init clears it (keyboard initialization). */
    Keyboard_Init();
    assert(!Keyboard_IsScanCodePressed(0x01));
    assert(!Keyboard_IsScanCodePressed(0x70));
    assert(KeyBufRP == KeyBufWP);

    /* The interrupt path still delivers what the software keyboard sent. */
    Keyboard_SendScanCode(0x02, 1);
    Keyboard_Int();
    assert(LastKey == 0x02);
    assert(mfp_irqs == 1);

    /* A physical key release must not cancel a software modifier lock. */
    Keyboard_Init();
    Keyboard_SendScanCode(0x70, 1);
    Keyboard_KeyDown(0x1e1);
    Keyboard_KeyUp(0x1e1);
    assert(Keyboard_IsScanCodePressed(0x70));
    assert(pop() == 0x70);
    assert(KeyBufRP == KeyBufWP);
    Keyboard_SendScanCode(0x70, 0);
    assert(pop() == 0xf0);
    assert(!Keyboard_IsScanCodePressed(0x70));

    /* Nor may software key-up release a physical key that is still down. */
    Keyboard_KeyDown(0x1e1);
    Keyboard_SendScanCode(0x70, 1);
    Keyboard_SendScanCode(0x70, 0);
    assert(Keyboard_IsScanCodePressed(0x70));
    assert(pop() == 0x70);
    assert(KeyBufRP == KeyBufWP);
    Keyboard_KeyUp(0x1e1);
    assert(pop() == 0xf0);

    /* Releasing shortcut/focus leftovers only affects the host source. */
    Keyboard_SendScanCode(0x71, 1);
    Keyboard_KeyDown('f');
    Keyboard_KeyDown('k');
    Keyboard_KeyDown(0x1e3); /* Physical CTRL overlaps software CTRL. */
    Keyboard_ReceiveCommand(0xf6);
    assert(pop() == 0x71);
    assert(pop() == 0x21);
    assert(pop() == 0x25);
    Keyboard_ReleaseHostKeys();
    assert(pop() == 0xa1);
    assert(pop() == 0xa5);
    assert(!Keyboard_IsScanCodePressed(0x21));
    assert(!Keyboard_IsScanCodePressed(0x25));
    assert(Keyboard_IsScanCodePressed(0x71));
    assert(Keyboard_GetLEDState() == 0x09);
    Keyboard_ReleaseHostKeys();
    Keyboard_KeyUp('f');
    Keyboard_KeyUp('k');
    assert(KeyBufRP == KeyBufWP);
    Keyboard_SendScanCode(0x71, 0);
    assert(pop() == 0xf1);

    /* Host repeat is retained and out-of-range table indices are ignored. */
    Keyboard_KeyDown('a');
    Keyboard_KeyDown('a');
    Keyboard_KeyUp('a');
    assert(pop() == 0x1e);
    assert(pop() == 0x1e);
    assert(pop() == 0x9e);
    Keyboard_KeyDown(0x200);
    Keyboard_KeyUp(0x200);
    assert(KeyBufRP == KeyBufWP);

    /* Machine reset forgets held keys from both sources without sending
     * breaks, drops queued codes, keeps the LEDs and bumps the counter. */
    Keyboard_Init();
    Keyboard_ReceiveCommand(0xf6);           /* Kana and CAPS on */
    Keyboard_SendScanCode(0x72, 1);          /* OPT.1 locked in the panel */
    Keyboard_KeyDown('a');                   /* A held on the host */
    {
        unsigned int before = Keyboard_GetResetCount();
        Keyboard_ResetKeys();
        assert(Keyboard_GetResetCount() == before + 1);
    }
    assert(KeyBufRP == KeyBufWP);
    assert(!Keyboard_IsScanCodePressed(0x72));
    assert(!Keyboard_IsScanCodePressed(0x1e));
    assert(Keyboard_GetLEDState() == 0x09);
    Keyboard_KeyUp('a');                     /* the guest never saw A: no break */
    Keyboard_SendScanCode(0x72, 0);          /* nor OPT.1 */
    assert(KeyBufRP == KeyBufWP);
    Keyboard_SendScanCode(0x72, 1);          /* a new press works as usual */
    assert(pop() == 0x72);
    Keyboard_SendScanCode(0x72, 0);
    assert(pop() == 0xf2);

    /* "Hold OPT.1 and reset": nothing goes out until the guest enables
     * the receive interrupt (a code sent earlier would never be taken and
     * would block every later key). Then the make code repeats while the
     * guest keeps up, and a single break ends the hold. */
    Keyboard_ResetKeys();
    assert(!Keyboard_IsOPT1HeldThroughReset());
    MFP[MFP_IERA] = 0;
    MFP[MFP_IMRA] = 0;
    Keyboard_HoldKeyAfterReset(0x72, 100);
    assert(Keyboard_IsOPT1HeldThroughReset());   /* the SCSI boot intercept asks */
    assert(Keyboard_IsScanCodePressed(0x72));    /* shown held meanwhile */
    for (int i = 0; i < 300; i++) Keyboard_Int();
    assert(KeyBufRP == KeyBufWP);
    assert(!KeyIntFlag);
    MFP[MFP_IERA] = 0x10;
    MFP[MFP_IMRA] = 0x10;
    {
        int makes = 0, breaks = 0;
        for (int i = 0; i < 120; i++) {
            Keyboard_Int();
            if (KeyIntFlag) {                /* the guest reads UDR */
                if (LastKey == 0x72) makes++;
                if (LastKey == 0xf2) breaks++;
                KeyIntFlag = 0;
            }
        }
        assert(makes > 1);
        assert(breaks == 1);
    }
    assert(!Keyboard_IsScanCodePressed(0x72));
    assert(KeyBufRP == KeyBufWP);

    /* Another key held through a reset is not a request for the standard
     * boot order, and the hold ending or a reset withdraws the request. */
    Keyboard_ResetKeys();
    Keyboard_HoldKeyAfterReset(0x71, 100);
    assert(!Keyboard_IsOPT1HeldThroughReset());
    Keyboard_ResetKeys();
    assert(!Keyboard_IsOPT1HeldThroughReset());

    /* A second reset cancels a hold in progress without a break. */
    Keyboard_HoldKeyAfterReset(0x72, 100);
    Keyboard_Int();
    KeyIntFlag = 0;
    Keyboard_ResetKeys();
    for (int i = 0; i < 120; i++) Keyboard_Int();
    assert(KeyBufRP == KeyBufWP);
    assert(!Keyboard_IsScanCodePressed(0x72));

    /* A guest that never enables the interrupt gets nothing, and the
     * hold is dropped after the wait limit. */
    Keyboard_ResetKeys();
    MFP[MFP_IERA] = 0;
    Keyboard_HoldKeyAfterReset(0x72, 100);
    for (int i = 0; i < 4 * 60 * 10 + 10; i++) Keyboard_Int();
    assert(KeyBufRP == KeyBufWP);
    assert(!Keyboard_IsScanCodePressed(0x72));
    MFP[MFP_IERA] = 0x10;

    /* The panel still holding OPT.1 when the hold ends keeps it down. */
    Keyboard_ResetKeys();
    KeyIntFlag = 0;
    Keyboard_HoldKeyAfterReset(0x72, 3);
    Keyboard_SendScanCode(0x72, 1);
    for (int i = 0; i < 5; i++) { Keyboard_Int(); KeyIntFlag = 0; }
    assert(Keyboard_IsScanCodePressed(0x72));

    /* Releasing OPT.1 from the panel or host while the reset hold is active
     * does not emit a premature break; one break goes out when the hold ends. */
    Keyboard_ResetKeys();
    MFP[MFP_IERA] = 0x10;
    MFP[MFP_IMRA] = 0x10;
    Keyboard_HoldKeyAfterReset(0x72, 4);
    Keyboard_Int();
    assert(LastKey == 0x72);
    KeyIntFlag = 0;
    Keyboard_SendScanCode(0x72, 1);
    Keyboard_SendScanCode(0x72, 0);
    Keyboard_KeyDown(0x1cc);                 /* OPT.1 via KeyTable */
    Keyboard_KeyUp(0x1cc);
    Keyboard_KeyDown(0x1cc);
    Keyboard_ReleaseHostKeys();
    assert(Keyboard_IsScanCodePressed(0x72));
    {
        int breaks = 0;
        for (int i = 0; i < 10; i++) {
            Keyboard_Int();
            if (KeyIntFlag) {
                if (LastKey == 0xf2) breaks++;
                KeyIntFlag = 0;
            }
        }
        assert(breaks == 1);
    }
    assert(!Keyboard_IsScanCodePressed(0x72));

    /* Keyboard_ResetKeys clears LastKey; Keyboard_Init clears any reset hold. */
    LastKey = 0x72;
    Keyboard_ResetKeys();
    assert(LastKey == 0);
    Keyboard_HoldKeyAfterReset(0x72, 10);
    assert(Keyboard_IsOPT1HeldThroughReset());
    Keyboard_Init();
    assert(!Keyboard_IsOPT1HeldThroughReset());

    printf("test_keyboard_scancode: OK\n");
    return 0;
}
