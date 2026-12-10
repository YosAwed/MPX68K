/* The external-SCSI SRAM view must be visible to X68000 code while enabled,
 * but must never be written into SRAM[] (which is saved to SRAM.DAT and
 * copied into the SASI-mode SRAM snapshot).
 */
#include <assert.h>
#include <stdio.h>
#include "common.h"
#include "prop.h"
#include "sram.h"

BYTE SysPort[7];
Win68Conf Config;
void SCSI_LogText(const char *text) { (void)text; }
DWORD cpu_readmem24_dword(DWORD adr) { (void)adr; return 0; }

static BYTE rd(DWORD adr) { return SRAM_Read(0xed0000 + adr); }

int main(void)
{
    SRAM_Init();
    SRAM[0x6f ^ 1] = 0xff;
    SRAM[0x70 ^ 1] = 0x00;

    SRAM_SetSCSIBoardOverlay(0);
    assert(rd(0x6f) == 0xff && rd(0x70) == 0x00);
    printf("PASS: overlay off reports real SRAM\n");

    SRAM_SetSCSIBoardOverlay(1);
    assert(rd(0x6f) == 'V' && rd(0x70) == 0x0f);
    assert(SRAM[0x6f ^ 1] == 0xff && SRAM[0x70 ^ 1] == 0x00);
    assert(rd(0x6e) == SRAM[0x6e ^ 1] && rd(0x71) == SRAM[0x71 ^ 1]);
    printf("PASS: overlay reports external SCSI without touching SRAM[]\n");

    /* A SWITCH.X-configured SCSI ID is kept; only the external bit is forced. */
    SysPort[5] = 0x31;
    SRAM_Write(0xed006f, 'V');
    SRAM_Write(0xed0070, 0x05);
    assert(rd(0x6f) == 'V' && rd(0x70) == 0x0d);
    assert(SRAM[0x70 ^ 1] == 0x05);
    printf("PASS: user SCSI ID kept, external bit forced\n");

    /* _BOOTINF after a ROM boot reports the ROM boot address: the synthetic
     * SCSI ROM's while the board is shown, the stored one otherwise. */
    SRAM[0x0c ^ 1] = 0x00; SRAM[0x0d ^ 1] = 0xfc; SRAM[0x0e ^ 1] = 0x00; SRAM[0x0f ^ 1] = 0x00;
    assert(rd(0x0c) == 0x00 && rd(0x0d) == 0xea && rd(0x0e) == 0x00 && rd(0x0f) == 0x20);
    assert(SRAM[0x0d ^ 1] == 0xfc);
    printf("PASS: overlay reports the SCSI ROM boot address without touching SRAM[]\n");

    SRAM_SetSCSIBoardOverlay(0);
    assert(rd(0x70) == 0x05);
    assert(rd(0x0d) == 0xfc);
    printf("PASS: overlay off restores real view\n");

    /* A SCSI boot makes the IPL ROM see HDD boot ($ED0018 = $80) without
     * replacing the BOOT setting SWITCH.X stored, so SRAM.DAT keeps it. */
    SRAM_Write(0xed0018, 0x90);
    SRAM_Write(0xed0019, 0x70);
    SRAM_SetBootDeviceOverride(0x80);
    assert(SRAM[0x18 ^ 1] == 0x90);
    assert(rd(0x18) == 0x80 && rd(0x19) == 0x70);
    printf("PASS: boot override reports HDD boot without touching SRAM[]\n");

    /* The IPL ROM reads it once per boot; SWITCH.X then sees the stored one. */
    assert(rd(0x18) == 0x90);
    printf("PASS: boot override covers only the next read\n");

    /* A reset that cancels it before the IPL ROM reads leaves SRAM[] visible. */
    SRAM_SetBootDeviceOverride(0x00);
    SRAM_SetBootDeviceOverride(-1);
    assert(rd(0x18) == 0x90);
    printf("PASS: cancelled boot override reports the stored BOOT setting\n");
    return 0;
}
