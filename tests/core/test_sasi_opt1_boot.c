/*
 * SCSI boot intercept state machine in sasi.c for Reset with OPT.1 Held.
 * Links the real sasi.c and fdc.c; SCSI/FDD/FUK/keyboard hooks are stubbed.
 */
#include <stdio.h>
#include <string.h>

#include "common.h"
#include "prop.h"
#include "ioc.h"
#include "sasi.h"
#include "fdc.h"
#include "fdd.h"

Win68Conf Config;
BYTE IOC_IntStat;
BYTE IOC_IntVect;
BYTE *s_disk_image_buffer[DISK_IMAGE_BUFFER_COUNT];
long s_disk_image_buffer_size[DISK_IMAGE_BUFFER_COUNT];

static int g_opt1_held = 0;
static int g_fuk_active = 0;
static int g_scsi_inject_calls = 0;
static int g_fuk_write_calls = 0;

void IRQH_IRQCallBack(BYTE irq) { (void)irq; }
void IRQH_Int(BYTE irq, void *handler) { (void)irq; (void)handler; }
void StatBar_HDD(int sw) { (void)sw; }
DWORD GetTickCount(void) { return 0; }
int Keyboard_IsOPT1HeldThroughReset(void) { return g_opt1_held; }
int SCSI_IsBlankImageMounted(void) { return 0; }
int SCSI_HasBootActivity(void) { return 0; }
void SCSI_LogText(const char *text) { (void)text; }
void SCSI_InjectBoot(void) { g_scsi_inject_calls++; }
int X68000_GetStorageBusMode(void) { return 1; }
int X68000_IsSCSIBootPending(void) { return 1; }
int X68000_SCSI_IsMounted(int host, int id) { (void)host; (void)id; return 1; }

int FUK_IsActive(void) { return g_fuk_active; }
BYTE FUK_Read(BYTE reg) { (void)reg; return 0xff; }
void FUK_Write(BYTE reg, BYTE data) { (void)reg; (void)data; g_fuk_write_calls++; }
void FUK_SetForceReady(int ready) { (void)ready; }

int FDD_IsReady(int drv) { (void)drv; return 0; }
int FDD_IsReadOnly(int drv) { (void)drv; return 0; }
int FDD_Seek(int drv, int trk, FDCID *id) { (void)drv; (void)trk; (void)id; return 0; }
int FDD_ReadID(int drv, FDCID *id) { (void)drv; (void)id; return 0; }
int FDD_GetCurrentID(int drv, FDCID *id) { (void)drv; (void)id; return 0; }
int FDD_Read(int drv, FDCID *id, unsigned char *buf) { (void)drv; (void)id; (void)buf; return 0; }
int FDD_ReadDiag(int drv, FDCID *id, FDCID *retid, unsigned char *buf) { (void)drv; (void)id; (void)retid; (void)buf; return 0; }
int FDD_Write(int drv, FDCID *id, unsigned char *buf, int del) { (void)drv; (void)id; (void)buf; (void)del; return 0; }
int FDD_WriteID(int drv, int trk, unsigned char *buf, int num) { (void)drv; (void)trk; (void)buf; (void)num; return 0; }
void FDD_EjectFD(int drive) { (void)drive; }
void FDD_SetAccess(int drv) { (void)drv; }
void FDD_SetBlink(int drv, int blink) { (void)drv; (void)blink; }
void FDD_SetEMask(int drv, int emask) { (void)drv; (void)emask; }

static int failures = 0;

#define CHECK(cond, msg) do { \
	if (cond) printf("PASS: %s\n", msg); \
	else { printf("FAIL: %s\n", msg); failures++; } \
} while (0)

static void reset_case(int arm, int opt1, int fuk)
{
	memset(&Config, 0, sizeof(Config));
	strcpy(Config.HDImage[0], "test.hds");
	g_opt1_held = opt1;
	g_fuk_active = fuk;
	g_scsi_inject_calls = 0;
	g_fuk_write_calls = 0;
	SASI_Init();
	FDC_Init();
	SASI_ArmSCSIBootIntercept(arm);
}

int main(void)
{
	/* 1. Normal reset: first SASI select injects SCSI boot immediately. */
	reset_case(1, 0, 0);
	SASI_Write(0xe96007, 0x01);
	CHECK(g_scsi_inject_calls == 1, "normal reset injects on first SASI select");
	SASI_Write(0xe96007, 0x01);
	CHECK(g_scsi_inject_calls == 1, "normal reset disarms after first injection");

	/* 2. Early FDC init before SASI init must not trigger OPT.1 fall-through early. */
	reset_case(1, 1, 0);
	FDC_Write(0xe94005, 0x01);
	SASI_Write(0xe96007, 0x01); /* IPL SASI init select #1 */
	SASI_Write(0xe96005, 0x00); /* SASI reset back to phase 0 */
	SASI_Write(0xe96007, 0x02); /* IPL SASI init select #2 */
	CHECK(g_scsi_inject_calls == 0, "OPT.1 reset defers across IPL SASI init selects");

	/* 3. OPT.1 reset with empty virtual FDD: FDC check then SASI select falls through. */
	SASI_Write(0xe96005, 0x00);
	FDC_Write(0xe94005, 0x01);  /* IPL checks FDD 0 media via $E94005 */
	SASI_Write(0xe96007, 0x01); /* IPL falls through to SASI HD0 */
	CHECK(g_scsi_inject_calls == 1, "OPT.1 reset falls through to SCSI HDD after empty FDD check");

	/* 4. OPT.1 reset with empty FLOPPY Ukun: works even if OPT.1 expires before FDD timeout. */
	reset_case(1, 1, 1);
	SASI_Write(0xe96007, 0x01); /* IPL SASI init */
	SASI_Write(0xe96005, 0x00);
	FDC_Write(0xe94007, 0x80);  /* IPL selects FDD 0 via FLOPPY Ukun */
	CHECK(g_fuk_write_calls == 1, "FLOPPY Ukun still receives FDC writes");
	g_opt1_held = 0;            /* 3-second OPT.1 hold expires while physical drive times out */
	SASI_Write(0xe96007, 0x01); /* IPL falls through to SASI HD0 */
	CHECK(g_scsi_inject_calls == 1, "OPT.1 + empty FLOPPY Ukun falls through even after hold expires");

	/* 5. OPT.1 reset with bootable floppy: the jump into the boot sector in
	 *    RAM disarms the fall-through. */
	reset_case(1, 1, 1);
	SASI_Write(0xe96007, 0x01); /* IPL SASI init */
	SASI_Write(0xe96005, 0x00);
	SASI_NotifyCPUAt(0xFF0D56); /* slices end in the IPL ROM ... */
	SASI_NotifyCPUAt(0xEA0070); /* ... and in the SCSI ROM's init entry */
	FDC_Write(0xe94007, 0x80);  /* IPL probes FDD 0 and boots floppy */
	SASI_NotifyCPUAt(0xEA0070);
	SASI_NotifyCPUAt(0x002000); /* CPU runs the boot sector at $2000 */
	SASI_Write(0xe96007, 0x01); /* Booted Human68k later probes SASI */
	CHECK(g_scsi_inject_calls == 0, "booted floppy OS probing SASI does not hijack into SCSI boot");

	/* 5b. Empty FDD with slices ending in expansion ROM and I/O space before
	 *     and after the FDD check: the fall-through to the HDD still happens. */
	reset_case(1, 1, 0);
	SASI_Write(0xe96007, 0x01); /* IPL SASI init */
	SASI_Write(0xe96005, 0x00);
	SASI_NotifyCPUAt(0xEA0070); /* SCSI ROM init entry */
	SASI_NotifyCPUAt(0xFC0000); /* internal SCSI ROM area */
	FDC_Write(0xe94005, 0x01);  /* IPL checks FDD 0: empty */
	SASI_NotifyCPUAt(0xEA0070);
	SASI_NotifyCPUAt(0xC00000); /* first address past main memory */
	SASI_Write(0xe96007, 0x01); /* IPL falls through to SASI HD0 */
	CHECK(g_scsi_inject_calls == 1, "expansion ROM execution does not cancel the HDD fall-through");

	/* 6. SASI mode (disarmed): never injects SCSI boot. */
	reset_case(0, 1, 0);
	SASI_Write(0xe96007, 0x01);
	SASI_Write(0xe96005, 0x00);
	FDC_Write(0xe94007, 0x80);
	SASI_Write(0xe96007, 0x01);
	CHECK(g_scsi_inject_calls == 0, "SASI mode never injects SCSI boot");

	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("all tests passed\n");
	return 0;
}
