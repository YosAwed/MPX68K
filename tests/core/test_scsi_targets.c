/*
 * SCSI IOCS calls on the synthetic SCSI bus (scsi.c), driven the way the
 * synthetic SCSI ROM drives them: registers set as the caller leaves them and
 * the command byte written to the trap port $E9F800.
 *
 * Covers which image answers each call when data disks are mounted at SCSI
 * IDs 1-6 next to the ID 0 boot disk: the probe and transfer commands, the
 * register shapes the ID 0 boot path relies on (d2/d4 heuristics), and the
 * low-level SELECT/CMDOUT/DATAIN/DATAOUT sequence.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "prop.h"
#include "ioc.h"
#include "sasi.h"
#include "scsi.h"
#include "c68k/c68k.h"

/* ---- what scsi.c and sasi.c need from the rest of the emulator ---- */
Win68Conf Config;
BYTE IOC_IntStat;
BYTE IOC_IntVect;
BYTE *s_disk_image_buffer[DISK_IMAGE_BUFFER_COUNT];
long s_disk_image_buffer_size[DISK_IMAGE_BUFFER_COUNT];
c68k_struc C68K;
WORD CRTC_VSTART, CRTC_VEND;
BYTE Pal_Regs[1024];
WORD TextPal[256];
WORD Pal16[65536];

static int g_bus_mode = 1;
static int g_mounted[8];

u32 C68k_Get_DReg(c68k_struc *cpu, u32 num) { return cpu->D[num]; }
u32 C68k_Get_AReg(c68k_struc *cpu, u32 num) { return cpu->A[num]; }
void C68k_Set_DReg(c68k_struc *cpu, u32 num, u32 val) { cpu->D[num] = val; }
u32 C68k_Get_SR(c68k_struc *cpu) { (void)cpu; return 0x2000; }
void C68k_Set_SR(c68k_struc *cpu, u32 val) { (void)cpu; (void)val; }
void C68k_Set_PC(c68k_struc *cpu, u32 val) { (void)cpu; (void)val; }
u32 C68k_Get_PC(c68k_struc *cpu) { (void)cpu; return 0; }
void cpu_setOPbase24(DWORD adr) { (void)adr; }
void Memory_SetSCSIMode(void) {}
void FASTCALL CRTC_Write(DWORD adr, BYTE data) { (void)adr; (void)data; }
void FASTCALL VCtrl_Write(DWORD adr, BYTE data) { (void)adr; (void)data; }
void TVRAM_SetAllDirty(void) {}
void SRAM_SetSCSIBoardOverlay(int enable) { (void)enable; }
void SRAM_SetBootDeviceOverride(int value) { (void)value; }
void IRQH_IRQCallBack(BYTE irq) { (void)irq; }
void IRQH_Int(BYTE irq, void *handler) { (void)irq; (void)handler; }
void StatBar_HDD(int sw) { (void)sw; }
DWORD GetTickCount(void) { return 0; }
int Keyboard_IsOPT1HeldThroughReset(void) { return 0; }
int X68000_GetStorageBusMode(void) { return g_bus_mode; }
int X68000_IsSCSIBootPending(void) { return 0; }
int X68000_SCSI_IsMounted(int host, int id) { return host == 0 && id >= 0 && id <= 6 && g_mounted[id]; }
int FDD_IsMounted(int drv) { (void)drv; return 0; }
void p6logd(const char *fmt, ...) { (void)fmt; }

/* Main memory the IOCS calls read their arguments from and copy data to. */
#define RAM_SIZE 0x100000
static BYTE g_ram[RAM_SIZE];

BYTE cpu_readmem24(DWORD adr) { adr &= 0xffffff; return adr < RAM_SIZE ? g_ram[adr] : 0xff; }
WORD cpu_readmem24_word(DWORD adr) { return (WORD)((cpu_readmem24(adr) << 8) | cpu_readmem24(adr + 1)); }
DWORD cpu_readmem24_dword(DWORD adr) { return ((DWORD)cpu_readmem24_word(adr) << 16) | cpu_readmem24_word(adr + 2); }
void cpu_writemem24(DWORD adr, BYTE data) { adr &= 0xffffff; if (adr < RAM_SIZE) g_ram[adr] = data; }
void cpu_writemem24_word(DWORD adr, WORD data) { cpu_writemem24(adr, (BYTE)(data >> 8)); cpu_writemem24(adr + 1, (BYTE)data); }
void cpu_writemem24_dword(DWORD adr, DWORD data) { cpu_writemem24_word(adr, (WORD)(data >> 16)); cpu_writemem24_word(adr + 2, (WORD)data); }

static int failures = 0;

#define CHECK(cond, msg) do { \
	if (cond) printf("PASS: %s\n", msg); \
	else { printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); failures++; } \
} while (0)

#define BLOCK 512
#define BUF 0x10000     /* data buffer the calls read into / write from */
#define CDB 0x8000      /* CDB buffer for _S_CMDOUT */
#define NO_DEVICE 0xFFFFFFFFU

/* Every block of target id's image starts with 'B', id, lba (big-endian
 * word) and is filled with id after that, so a read shows where it came from. */
static void mount(int id, DWORD blocks)
{
	int slot = SCSI_TARGET_SLOT(id);
	BYTE *img = SASI_HDDReplaceBuffer(slot, (long)(blocks * BLOCK));
	for (DWORD lba = 0; lba < blocks; lba++) {
		BYTE *b = img + lba * BLOCK;
		memset(b, 0x80 | id, BLOCK);
		b[0] = 'B';
		b[1] = (BYTE)id;
		b[2] = (BYTE)(lba >> 8);
		b[3] = (BYTE)lba;
	}
	g_mounted[id] = 1;
}

/* 1 when RAM at adr holds block lba of target id's image. */
static int ram_holds_block(DWORD adr, int id, DWORD lba)
{
	const BYTE *b = g_ram + adr;
	if (b[0] != 'B' || b[1] != id || b[2] != (BYTE)(lba >> 8) || b[3] != (BYTE)lba) {
		return 0;
	}
	for (int i = 4; i < BLOCK; i++) {
		if (b[i] != (0x80 | id)) return 0;
	}
	return 1;
}

/* Issues SCSI IOCS call cmd with the given registers; returns d0. */
static DWORD iocs(BYTE cmd, DWORD d1, DWORD d2, DWORD d3, DWORD d4, DWORD d5, DWORD a1)
{
	C68K.D[0] = 0x12345678;
	C68K.D[1] = d1;
	C68K.D[2] = d2;
	C68K.D[3] = d3;
	C68K.D[4] = d4;
	C68K.D[5] = d5;
	C68K.A[1] = a1;
	SCSI_Write(0xe9f800, cmd);
	return C68K.D[0];
}

static void clear_buf(void)
{
	memset(g_ram + BUF, 0xEE, 8 * BLOCK);
}

static DWORD be32(DWORD adr)
{
	return ((DWORD)g_ram[adr] << 24) | ((DWORD)g_ram[adr + 1] << 16) |
	       ((DWORD)g_ram[adr + 2] << 8) | g_ram[adr + 3];
}

/* _S_READ (d1 = function, d2 = LBA, d3 = blocks, d4 = ID, d5 = 1: 512 bytes). */
static DWORD s_read(DWORD lba, DWORD blocks, DWORD id)
{
	clear_buf();
	return iocs(0x21, 0x21, lba, blocks, id, 1, BUF);
}

static DWORD s_readext(DWORD lba, DWORD blocks, DWORD id)
{
	clear_buf();
	return iocs(0x26, 0x26, lba, blocks, id, 1, BUF);
}

/* Low-level path: SELECT id, CMDOUT a READ(10)/READ CAPACITY CDB, DATAIN. */
static DWORD select_id(DWORD id)
{
	return iocs(0xA1, 0xA1, 0, 0, id, 7, 0);
}

static void cmdout(const BYTE *cdb, int len)
{
	memcpy(g_ram + CDB, cdb, (size_t)len);
	iocs(0xA3, 0xA3, 0, (DWORD)len, 0, 0, CDB);
}

static DWORD datain(DWORD bytes)
{
	clear_buf();
	return iocs(0xA4, 0xA4, 0, bytes, 0, 0, BUF);
}

static DWORD dataout(DWORD bytes)
{
	return iocs(0xA5, 0xA5, 0, bytes, 0, 0, BUF);
}

static void write10(DWORD lba, DWORD blocks)
{
	BYTE cdb[10] = { 0x2A, 0, (BYTE)(lba >> 24), (BYTE)(lba >> 16), (BYTE)(lba >> 8), (BYTE)lba,
	                 0, (BYTE)(blocks >> 8), (BYTE)blocks, 0 };
	cmdout(cdb, 10);
}

static void read10(DWORD lba, DWORD blocks)
{
	BYTE cdb[10] = { 0x28, 0, (BYTE)(lba >> 24), (BYTE)(lba >> 16), (BYTE)(lba >> 8), (BYTE)lba,
	                 0, (BYTE)(blocks >> 8), (BYTE)blocks, 0 };
	cmdout(cdb, 10);
}

/* The register shapes the ID 0 boot path sends: each one reads ID 0's image
 * with the LBA and count the heuristic derives, whatever else is mounted. */
static void check_id0_heuristics(const char *when)
{
	char msg[160];

	/* _S_READEXT with d2 = 0 takes the LBA from d4's top byte. */
	clear_buf();
	CHECK(iocs(0x26, 0x26, 0, 1, 0x0600FFFF, 1, BUF) == 0 && ram_holds_block(BUF, 0, 6),
	      (snprintf(msg, sizeof(msg), "%s: READEXT d2=0 d4=$0600FFFF reads ID 0 LBA 6", when), msg));

	/* _S_READ with metadata in d3 takes the byte count from d4 (2 blocks). */
	clear_buf();
	CHECK(iocs(0x21, 0x21, 4, 0x40020800, 0x00000402, 1, BUF) == 0 &&
	      ram_holds_block(BUF, 0, 4) && ram_holds_block(BUF + BLOCK, 0, 5) &&
	      g_ram[BUF + 2 * BLOCK] == 0xEE,
	      (snprintf(msg, sizeof(msg), "%s: READ d3=$40020800 d4=$402 reads ID 0 LBA 4-5 only", when), msg));
	clear_buf();
	CHECK(iocs(0x26, 0x26, 7, 0x40020800, 0x00000402, 1, BUF) == 0 &&
	      ram_holds_block(BUF, 0, 7) && ram_holds_block(BUF + BLOCK, 0, 8) &&
	      g_ram[BUF + 2 * BLOCK] == 0xEE,
	      (snprintf(msg, sizeof(msg), "%s: READEXT d3=$40020800 d4=$402 reads ID 0 LBA 7-8 only", when), msg));

	/* Packed boot encoding: d1 = $0640, LBA in d2's low byte, count in d4. */
	clear_buf();
	CHECK(iocs(0x21, 0x0640, 0x0003, 0x06420643, 2, 1, BUF) == 0 &&
	      ram_holds_block(BUF, 0, 3) && ram_holds_block(BUF + BLOCK, 0, 4) &&
	      g_ram[BUF + 2 * BLOCK] == 0xEE,
	      (snprintf(msg, sizeof(msg), "%s: packed READ d1=$0640 d4=2 reads ID 0 LBA 3-4", when), msg));

	/* $2F takes its block count from d4. */
	clear_buf();
	CHECK(iocs(0x2f, 0x2f, 8, 0, 2, 1, BUF) == 0 &&
	      ram_holds_block(BUF, 0, 8) && ram_holds_block(BUF + BLOCK, 0, 9) &&
	      g_ram[BUF + 2 * BLOCK] == 0xEE,
	      (snprintf(msg, sizeof(msg), "%s: $2F d4=2 reads ID 0 LBA 8-9", when), msg));
}

int main(void)
{
	memset(&Config, 0, sizeof(Config));
	SASI_Init();
	SCSI_Init();
	g_bus_mode = 1;

	/* ---- only ID 0 mounted ---- */
	mount(0, 128);

	CHECK(iocs(0x20, 0x20, 0, 36, 0, 0, BUF) == 0 && memcmp(g_ram + BUF + 8, "PX68K", 5) == 0,
	      "INQUIRY on ID 0 answers");
	CHECK(iocs(0x25, 0x25, 0, 0, 0, 0, BUF) == 0 && be32(BUF) == 127 && be32(BUF + 4) == BLOCK,
	      "READCAP on ID 0 reports its 128 blocks of 512 bytes");
	CHECK(iocs(0x24, 0x24, 0, 0, 0, 0, 0) == 0, "TESTUNIT on ID 0 is ready");
	CHECK(iocs(0x20, 0x20, 0, 36, 3, 0, BUF) == NO_DEVICE, "INQUIRY on unmounted ID 3 finds no device");
	CHECK(iocs(0x24, 0x24, 0, 0, 3, 0, 0) == NO_DEVICE, "TESTUNIT on unmounted ID 3 finds no device");
	CHECK(iocs(0x25, 0x25, 0, 0, 7, 0, BUF) == NO_DEVICE, "READCAP on ID 7 (the host) finds no device");
	CHECK(select_id(3) == NO_DEVICE, "SELECT of unmounted ID 3 finds no device");

	CHECK(s_read(5, 1, 0) == 0 && ram_holds_block(BUF, 0, 5), "_S_READ d4=0 reads ID 0 LBA 5");
	CHECK(s_readext(9, 2, 0) == 0 && ram_holds_block(BUF, 0, 9) && ram_holds_block(BUF + BLOCK, 0, 10),
	      "_S_READEXT d4=0 reads ID 0 LBA 9-10");
	check_id0_heuristics("ID 0 only");

	CHECK(select_id(0) == 0, "SELECT of ID 0 answers");
	read10(12, 1);
	CHECK(datain(BLOCK) == 0 && ram_holds_block(BUF, 0, 12), "READ(10) after SELECT ID 0 reads ID 0 LBA 12");

	SASI_ClearDirtyFlag(0);
	memset(g_ram + BUF, 0x3C, BLOCK);
	CHECK(iocs(0x22, 0x22, 3, 1, 0, 1, BUF) == 0, "_S_WRITE d4=0 succeeds");
	CHECK(s_disk_image_buffer[HDD_BUFFER_INDEX(0)][3 * BLOCK] == 0x3C, "the write lands in ID 0's LBA 3");
	CHECK(SASI_IsDirty(0), "the write dirties slot 0");
	mount(0, 128);

	/* ---- data disks at IDs 1, 2, 4, 5, 6 (ID n has 32 + 16n blocks); ID 3 empty ---- */
	for (int id = 1; id <= 6; id++) {
		if (id != 3) mount(id, 32 + 16 * id);
	}

	CHECK(iocs(0x20, 0x20, 0, 36, 2, 0, BUF) == 0 && memcmp(g_ram + BUF + 8, "PX68K", 5) == 0,
	      "INQUIRY on ID 2 answers");
	CHECK(iocs(0x25, 0x25, 0, 0, 2, 0, BUF) == 0 && be32(BUF) == 63 && be32(BUF + 4) == BLOCK,
	      "READCAP on ID 2 reports its own 64 blocks");
	CHECK(iocs(0x25, 0x25, 0, 0, 6, 0, BUF) == 0 && be32(BUF) == 127,
	      "READCAP on ID 6 reports its own 128 blocks");
	CHECK(iocs(0x25, 0x25, 0, 0, 0, 0, BUF) == 0 && be32(BUF) == 127,
	      "READCAP on ID 0 still reports ID 0's 128 blocks");
	CHECK(iocs(0x29, 0x29, 0, 12, 4, 0, BUF) == 0 &&
	      g_ram[BUF + 5] == 0 && g_ram[BUF + 6] == 0 && g_ram[BUF + 7] == 96,
	      "MODESENSE on ID 4 reports its own 96 blocks");
	CHECK(iocs(0x24, 0x24, 0, 0, 5, 0, 0) == 0, "TESTUNIT on ID 5 is ready");
	CHECK(iocs(0x20, 0x20, 0, 36, 3, 0, BUF) == NO_DEVICE, "INQUIRY on unmounted ID 3 still finds no device");
	CHECK(iocs(0x24, 0x24, 0, 0, 3, 0, 0) == NO_DEVICE, "TESTUNIT on unmounted ID 3 still finds no device");
	CHECK(iocs(0x20, 0x20, 0, 36, 7, 0, BUF) == NO_DEVICE, "INQUIRY on ID 7 (the host) finds no device");

	CHECK(s_read(5, 1, 2) == 0 && ram_holds_block(BUF, 2, 5), "_S_READ d4=2 reads ID 2 LBA 5");
	CHECK(s_read(5, 1, 0) == 0 && ram_holds_block(BUF, 0, 5), "_S_READ d4=0 reads ID 0 LBA 5");
	CHECK(s_readext(9, 2, 2) == 0 && ram_holds_block(BUF, 2, 9) && ram_holds_block(BUF + BLOCK, 2, 10),
	      "_S_READEXT d4=2 reads ID 2 LBA 9-10");
	CHECK(s_readext(9, 2, 0) == 0 && ram_holds_block(BUF, 0, 9), "_S_READEXT d4=0 reads ID 0 LBA 9");
	CHECK(s_readext(70, 1, 2) == NO_DEVICE, "_S_READEXT past the end of ID 2 fails");
	check_id0_heuristics("IDs 1-6 mounted");

	for (int slot = 0; slot < HDD_IMAGE_SLOTS; slot++) SASI_ClearDirtyFlag(slot);
	memset(g_ram + BUF, 0x5A, BLOCK);
	CHECK(iocs(0x22, 0x22, 3, 1, 2, 1, BUF) == 0, "_S_WRITE d4=2 succeeds");
	CHECK(s_disk_image_buffer[HDD_BUFFER_INDEX(SCSI_TARGET_SLOT(2))][3 * BLOCK] == 0x5A &&
	      s_disk_image_buffer[HDD_BUFFER_INDEX(0)][3 * BLOCK] == 'B',
	      "the write lands in ID 2's LBA 3, not ID 0's");
	CHECK(SASI_IsDirty(SCSI_TARGET_SLOT(2)) && !SASI_IsDirty(0) && !SASI_IsDirty(SCSI_TARGET_SLOT(1)),
	      "the write dirties ID 2's slot only");
	SASI_ClearDirtyFlag(SCSI_TARGET_SLOT(2));
	CHECK(iocs(0x27, 0x27, 4, 1, 5, 1, BUF) == 0 &&
	      s_disk_image_buffer[HDD_BUFFER_INDEX(SCSI_TARGET_SLOT(5))][4 * BLOCK] == 0x5A &&
	      SASI_IsDirty(SCSI_TARGET_SLOT(5)) && !SASI_IsDirty(0),
	      "_S_WRITEEXT d4=5 writes and dirties ID 5 only");

	CHECK(select_id(2) == 0, "SELECT of ID 2 answers");
	read10(12, 1);
	CHECK(datain(BLOCK) == 0 && ram_holds_block(BUF, 2, 12), "READ(10) after SELECT ID 2 reads ID 2 LBA 12");
	{
		BYTE cdb[10] = { 0x25 };
		cmdout(cdb, 10);
		CHECK(datain(8) == 0 && be32(BUF) == 63, "READ CAPACITY after SELECT ID 2 reports ID 2's last LBA");
	}
	for (int slot = 0; slot < HDD_IMAGE_SLOTS; slot++) SASI_ClearDirtyFlag(slot);
	CHECK(select_id(4) == 0, "SELECT of ID 4 answers");
	write10(2, 1);
	memset(g_ram + BUF, 0x4D, BLOCK);
	dataout(BLOCK);
	CHECK(s_disk_image_buffer[HDD_BUFFER_INDEX(SCSI_TARGET_SLOT(4))][2 * BLOCK] == 0x4D &&
	      SASI_IsDirty(SCSI_TARGET_SLOT(4)) && !SASI_IsDirty(0),
	      "WRITE(10) after SELECT ID 4 writes and dirties ID 4 only");
	CHECK(select_id(0) == 0, "SELECT of ID 0 answers");
	read10(12, 1);
	CHECK(datain(BLOCK) == 0 && ram_holds_block(BUF, 0, 12), "READ(10) after SELECT ID 0 reads ID 0 LBA 12");

	/* An ejected data disk stops answering. */
	g_mounted[2] = 0;
	CHECK(iocs(0x20, 0x20, 0, 36, 2, 0, BUF) == NO_DEVICE, "INQUIRY on ejected ID 2 finds no device");
	CHECK(s_read(5, 1, 2) == 0 && ram_holds_block(BUF, 0, 5), "_S_READ d4=2 after the eject reads ID 0 as before");
	g_mounted[2] = 1;

	/* SCSI-U keeps its single target: d4 never selects an image there. */
	g_bus_mode = 2;
	CHECK(s_read(5, 1, 2) != 0 && !ram_holds_block(BUF, 2, 5), "SCSI-U: _S_READ d4=2 does not read ID 2's image");
	g_bus_mode = 1;

	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("all tests passed\n");
	return 0;
}
