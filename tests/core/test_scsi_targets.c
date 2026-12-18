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


/* ---- the Human68k block device driver at $EA0100 ---- */

/* Human68k partition layout the driver tests use: 1024-byte sectors, one
 * reserved (boot) sector, two 1-sector FATs, a 1-sector root directory. */
#define PSEC 1024
#define PART_SECTORS 100
#define FAT_SEC 1
#define ROOT_SEC 3
#define CONFIG_SEC 4   /* cluster 2 */
#define PKT 0x9000
#define DEV_BUF 0x20000
#define BRK_IN 0x30010
#define SHELL_LINE "SHELL=\\COMMAND.X /P\r\n"

static DWORD g_part_off[8];

static void put_be16(BYTE *p, WORD v) { p[0] = (BYTE)(v >> 8); p[1] = (BYTE)v; }
static void put_be32(BYTE *p, DWORD v) { put_be16(p, (WORD)(v >> 16)); put_be16(p + 2, (WORD)v); }

static void put_dirent(BYTE *e, const char *name11, WORD cluster, DWORD size)
{
	memcpy(e, name11, 11);
	e[0x0B] = 0x20;
	e[0x1A] = (BYTE)cluster;
	e[0x1B] = (BYTE)(cluster >> 8);
	e[0x1C] = (BYTE)size;
	e[0x1D] = (BYTE)(size >> 8);
	e[0x1E] = (BYTE)(size >> 16);
	e[0x1F] = (BYTE)(size >> 24);
}

/* Mounts a Human68k-formatted disk at SCSI ID id: X68SCSI1 header, a
 * partition table with one "Human68k" partition starting at partK KB, and
 * that partition's boot sector, FATs, root directory and data. Data sector n
 * starts with 'S', id, n and is filled with id. */
static void mount_human(int id, DWORD partK, const char *config, WORD fat2, const char *name11)
{
	DWORD partOff = partK * 1024;
	long size = (long)(partOff + PART_SECTORS * PSEC);
	int slot = SCSI_TARGET_SLOT(id);
	BYTE *img;
	BYTE *part;
	BYTE *fat;
	BYTE *root;

	SASI_ClearDirtyFlag(slot);
	img = SASI_HDDReplaceBuffer(slot, size);
	memset(img, 0, (size_t)size);
	memcpy(img, "X68SCSI1", 8);
	put_be16(img + 8, 512);
	memcpy(img + 0x800, "X68K", 4);
	memcpy(img + 0x810, "Human68k", 8);
	put_be32(img + 0x818, partK);
	put_be32(img + 0x81C, PART_SECTORS);

	part = img + partOff;
	part[0] = 0x60;
	part[1] = 0x20;
	put_be16(part + 0x12, PSEC);      /* bytes per sector */
	part[0x14] = 1;                   /* sectors per cluster */
	part[0x15] = 2;                   /* FATs */
	put_be16(part + 0x16, 1);         /* reserved sectors */
	put_be16(part + 0x18, 32);        /* root entries */
	put_be16(part + 0x1A, PART_SECTORS);
	part[0x1C] = 0xF7;                /* media */
	part[0x1D] = 1;                   /* sectors per FAT */

	for (int sec = 5; sec < PART_SECTORS; sec++) {
		BYTE *b = part + sec * PSEC;
		memset(b, id, PSEC);
		b[0] = 'S';
		b[1] = (BYTE)id;
		b[2] = (BYTE)sec;
	}
	for (int f = 0; f < 2; f++) {
		fat = part + (FAT_SEC + f) * PSEC;
		put_be16(fat + 0, 0xFFF7);
		put_be16(fat + 2, 0xFFFF);
		put_be16(fat + 4, fat2);       /* cluster 2 (CONFIG.SYS) */
		put_be16(fat + 6, 0xFFFF);     /* cluster 3 */
	}
	root = part + ROOT_SEC * PSEC;
	put_dirent(root, "CONFIG  SYS", 2, (DWORD)strlen(config) + 1);  /* text + ^Z */
	put_dirent(root + 32, name11, 3, 5);
	memcpy(part + CONFIG_SEC * PSEC, config, strlen(config));
	part[CONFIG_SEC * PSEC + strlen(config)] = 0x1A;

	g_part_off[id] = partOff;
	g_mounted[id] = 1;
}

static const BYTE *part_sector(int id, DWORD sec)
{
	return s_disk_image_buffer[HDD_BUFFER_INDEX(SCSI_TARGET_SLOT(id))] + g_part_off[id] + sec * PSEC;
}

/* Builds a request packet the way the kernel does and runs it through the
 * driver's strategy and interrupt entries. Returns the error byte (+3). */
static BYTE dev_request(BYTE unit, BYTE cmd, DWORD addr0E, DWORD count12, DWORD sec16)
{
	memset(g_ram + PKT, 0, 0x1A);
	g_ram[PKT + 0] = 0x1A;
	g_ram[PKT + 1] = unit;
	g_ram[PKT + 2] = cmd;
	put_be32(g_ram + PKT + 0x0E, addr0E);
	put_be32(g_ram + PKT + 0x12, count12);
	put_be32(g_ram + PKT + 0x16, sec16);
	C68K.A[5] = PKT;
	SCSI_Write(0xe9f802, 0x02);
	SCSI_Write(0xe9f802, 0x01);
	return g_ram[PKT + 3];
}

static BYTE dev_read(BYTE unit, DWORD sec)
{
	memset(g_ram + DEV_BUF, 0xEE, PSEC);
	return dev_request(unit, 4, DEV_BUF, 1, sec);
}

static DWORD le32(const BYTE *p)
{
	return (DWORD)p[0] | ((DWORD)p[1] << 8) | ((DWORD)p[2] << 16) | ((DWORD)p[3] << 24);
}

/* Fresh driver state with the driver linked behind a NUL device, as after
 * the kernel loads. */
static void boot_driver(void)
{
	SCSI_Init();
	memset(g_ram + 0x6800, 0, 0x20);
	put_be32(g_ram + 0x6800, 0xFFFFFFFF);
	put_be16(g_ram + 0x6804, 0x8024);
	memcpy(g_ram + 0x680E, "NUL     ", 8);
	SCSI_LinkDeviceDriver();
}

/* With only ID 0 mounted the driver exposes one unit exactly as it did
 * before it learned about IDs 1-6: same break area, BPB layout and replies. */
static void check_block_driver_one_unit(void)
{
	const char *config = "FILES=30\r\nBUFFERS=10\r\n";
	DWORD workBase = (BRK_IN + 0x1f) & ~0x1fU;
	const BYTE *bpb;
	DWORD i;
	int same;

	for (int id = 0; id <= 6; id++) g_mounted[id] = 0;
	for (int slot = 0; slot < HDD_IMAGE_SLOTS; slot++) SASI_ClearDirtyFlag(slot);
	mount_human(0, 34, config, 0xFFFF, "lower   txt");
	boot_driver();

	CHECK(dev_request(0, 0, BRK_IN, 0, 0) == 0, "INIT with ID 0 only succeeds");
	CHECK(g_ram[PKT + 0x0D] == 1, "INIT with ID 0 only reports 1 unit");
	CHECK(be32(PKT + 0x0E) == workBase + 0x80, "INIT reserves $80 bytes from the 32-byte aligned break");
	CHECK(be32(PKT + 0x12) == workBase + 0x40, "INIT returns the BPB pointer array at break+$40");
	CHECK(be32(workBase + 0x40) == workBase && be32(workBase + 0x44) == 0,
	      "the pointer array holds the one BPB at the break, then 0");
	bpb = part_sector(0, 0) + 0x12;
	CHECK(memcmp(g_ram + workBase, bpb, 16) == 0 && be32(workBase + 16) == 34,
	      "the BPB is ID 0's boot sector BPB with hidden sectors = 34 KB / 1 KB");
	CHECK(be32(workBase + 0x30) == workBase, "the indirect cell at break+$30 points at the BPB");

	CHECK(dev_request(0, 1, 0, 0, 0) == 0 && g_ram[PKT + 0x0E] == 0, "MEDIA CHECK #1 says unknown");
	CHECK(dev_request(0, 1, 0, 0, 0) == 0 && g_ram[PKT + 0x0E] == 0, "MEDIA CHECK #2 says unknown");
	CHECK(dev_request(0, 1, 0, 0, 0) == 0 && g_ram[PKT + 0x0E] == 1, "MEDIA CHECK #3 says not changed");
	CHECK(dev_request(0, 2, 0, 0, 0) == 0 && be32(PKT + 0x12) == workBase + 0x30,
	      "BUILD BPB returns the indirect cell");
	g_ram[PKT + 0x0D] = 0;
	CHECK(dev_request(0, 5, 0, 0, 0) == 0 && g_ram[PKT + 0x0D] == 0x42, "drive control reports a ready fixed disk ($42)");

	CHECK(dev_read(0, ROOT_SEC) == 0, "READ of the root directory succeeds");
	CHECK(memcmp(g_ram + DEV_BUF, "CONFIG  SYS", 11) == 0 &&
	      le32(g_ram + DEV_BUF + 0x1C) == strlen(config) + 1 + strlen(SHELL_LINE),
	      "unit 0: the root entry of CONFIG.SYS grows by the appended SHELL line");
	CHECK(memcmp(g_ram + DEV_BUF + 32, "LOWER   TXT", 11) == 0, "unit 0: root short names are uppercased");
	CHECK(dev_read(0, CONFIG_SEC) == 0 &&
	      memcmp(g_ram + DEV_BUF, "FILES=30\r\nBUFFERS=10\r\n" SHELL_LINE "\x1A", strlen(config) + strlen(SHELL_LINE) + 1) == 0,
	      "unit 0: CONFIG.SYS reads back with the default SHELL line appended");
	CHECK(dev_read(0, FAT_SEC) == 0 &&
	      g_ram[DEV_BUF + 3] == 0xFF && g_ram[DEV_BUF + 4] == 0xFF && g_ram[DEV_BUF + 5] == 0xFF,
	      "unit 0: the FAT reads back packed to 12 bits");
	CHECK(dev_read(0, 7) == 0 && memcmp(g_ram + DEV_BUF, part_sector(0, 7), PSEC) == 0,
	      "READ sector 7 returns ID 0's partition sector 7");
	CHECK(dev_read(1, 8) == 0 && memcmp(g_ram + DEV_BUF, part_sector(0, 8), PSEC) == 0,
	      "with one unit the unit byte is not checked: unit 1 READ returns ID 0's sector 8");

	memset(g_ram + DEV_BUF, 0x77, PSEC);
	CHECK(dev_request(0, 8, DEV_BUF, 1, 9) == 0, "WRITE sector 9 succeeds");
	for (i = 0, same = 1; i < PSEC; i++) same &= part_sector(0, 9)[i] == 0x77;
	CHECK(same, "the write lands in ID 0's partition sector 9");
	CHECK(SASI_IsDirty(0) && !SASI_IsDirty(SCSI_TARGET_SLOT(2)), "the write dirties slot 0 only");
	SASI_ClearDirtyFlag(0);
}

/* Data disks at IDs 1-6 become units 1.. in ID order, each exposing its first
 * Human68k partition; unit 0 stays ID 0's boot partition with its workarounds. */
static void check_block_driver_two_units(void)
{
	const char *config0 = "FILES=30\r\nBUFFERS=10\r\n";
	const char *config2 = "FILES=30\r\nREM x\r\n";
	DWORD workBase = (BRK_IN + 0x1f) & ~0x1fU;
	DWORD bpb1;
	BYTE id2_config[PSEC];
	DWORD i;
	int same;

	for (int id = 0; id <= 6; id++) g_mounted[id] = 0;
	for (int slot = 0; slot < HDD_IMAGE_SLOTS; slot++) SASI_ClearDirtyFlag(slot);
	mount_human(0, 34, config0, 0xFFFF, "lower   txt");
	mount_human(2, 48, config2, 0x0003, "readme  txt");
	memset(SASI_HDDReplaceBuffer(SCSI_TARGET_SLOT(4), 0x20000), 0, 0x20000);  /* unformatted */
	g_mounted[4] = 1;
	memcpy(id2_config, part_sector(2, CONFIG_SEC), PSEC);
	boot_driver();

	CHECK(dev_request(0, 0, BRK_IN, 0, 0) == 0, "INIT with IDs 0, 2 and blank 4 succeeds");
	CHECK(g_ram[PKT + 0x0D] == 2, "INIT reports 2 units: ID 0 and ID 2, not the unformatted ID 4");
	CHECK(be32(PKT + 0x0E) == workBase + 0xC0, "INIT reserves $40 more bytes for unit 1");
	CHECK(be32(PKT + 0x12) == workBase + 0x40, "the BPB pointer array stays at break+$40");
	bpb1 = be32(workBase + 0x44);
	CHECK(be32(workBase + 0x40) == workBase && bpb1 == workBase + 0x80 && be32(workBase + 0x48) == 0,
	      "the pointer array holds unit 0's BPB, unit 1's BPB, then 0");
	CHECK(memcmp(g_ram + workBase, part_sector(0, 0) + 0x12, 16) == 0 && be32(workBase + 16) == 34,
	      "unit 0's BPB is ID 0's with 34 hidden sectors");
	CHECK(memcmp(g_ram + bpb1, part_sector(2, 0) + 0x12, 16) == 0 && be32(bpb1 + 16) == 48,
	      "unit 1's BPB is ID 2's with 48 hidden sectors");

	CHECK(dev_request(0, 1, 0, 0, 0) == 0 && g_ram[PKT + 0x0E] == 0, "unit 0 MEDIA CHECK #1 says unknown");
	CHECK(dev_request(1, 1, 0, 0, 0) == 0 && g_ram[PKT + 0x0E] == 0, "unit 1 MEDIA CHECK #1 says unknown");
	CHECK(dev_request(0, 1, 0, 0, 0) == 0 && g_ram[PKT + 0x0E] == 0, "unit 0 MEDIA CHECK #2 says unknown");
	CHECK(dev_request(0, 1, 0, 0, 0) == 0 && g_ram[PKT + 0x0E] == 1, "unit 0 MEDIA CHECK #3 says not changed");
	CHECK(dev_request(1, 1, 0, 0, 0) == 0 && g_ram[PKT + 0x0E] == 0, "unit 1 MEDIA CHECK #2 still says unknown");
	CHECK(dev_request(1, 1, 0, 0, 0) == 0 && g_ram[PKT + 0x0E] == 1, "unit 1 MEDIA CHECK #3 says not changed");
	CHECK(dev_request(1, 2, 0, 0, 0) == 0 && be32(PKT + 0x12) == bpb1 + 0x30 && be32(bpb1 + 0x30) == bpb1,
	      "unit 1 BUILD BPB returns unit 1's indirect cell");
	CHECK(dev_request(0, 2, 0, 0, 0) == 0 && be32(PKT + 0x12) == workBase + 0x30,
	      "unit 0 BUILD BPB still returns unit 0's indirect cell");
	g_ram[PKT + 0x0D] = 0;
	CHECK(dev_request(1, 5, 0, 0, 0) == 0 && g_ram[PKT + 0x0D] == 0x42, "unit 1 drive control reports $42");

	CHECK(dev_read(1, CONFIG_SEC) == 0 && memcmp(g_ram + DEV_BUF, id2_config, PSEC) == 0,
	      "unit 1: a sector starting with FILE (a CONFIG.SYS with a REM line) reads back unpatched");
	CHECK(dev_read(1, ROOT_SEC) == 0 && memcmp(g_ram + DEV_BUF, part_sector(2, ROOT_SEC), PSEC) == 0,
	      "unit 1: the root directory reads back as on disk (CONFIG.SYS size, lowercase names)");
	CHECK(dev_read(0, ROOT_SEC) == 0 &&
	      le32(g_ram + DEV_BUF + 0x1C) == strlen(config0) + 1 + strlen(SHELL_LINE) &&
	      memcmp(g_ram + DEV_BUF + 32, "LOWER   TXT", 11) == 0,
	      "unit 0: the root directory still gets the CONFIG.SYS size and name patches");
	CHECK(dev_read(0, CONFIG_SEC) == 0 &&
	      memcmp(g_ram + DEV_BUF, "FILES=30\r\nBUFFERS=10\r\n" SHELL_LINE "\x1A", strlen(config0) + strlen(SHELL_LINE) + 1) == 0,
	      "unit 0: CONFIG.SYS still reads back with the SHELL line appended");
	CHECK(dev_read(1, CONFIG_SEC) == 0 && memcmp(g_ram + DEV_BUF, id2_config, PSEC) == 0,
	      "unit 1: its sector 4 stays unpatched once unit 0's CONFIG.SYS sector is known");
	CHECK(dev_read(1, FAT_SEC) == 0 &&
	      g_ram[DEV_BUF + 3] == 0x03 && g_ram[DEV_BUF + 4] == 0xF0 && g_ram[DEV_BUF + 5] == 0xFF,
	      "unit 1: ID 2's FAT reads back packed to 12 bits");
	/* Writing the packed FAT12 sector back (with a new cluster 4 -> 5 -> EOF chain)
	 * must store big-endian FAT16 entries without corrupting existing links, bad-cluster
	 * markers (0xFFF7), or ROOT_SEC. */
	{
		BYTE saved_root[PSEC];
		BYTE *fat2_mut = s_disk_image_buffer[HDD_BUFFER_INDEX(SCSI_TARGET_SLOT(2))] +
		                 g_part_off[2] + FAT_SEC * PSEC;
		const BYTE *fat2;
		/* Seed cluster 6 with a bad-cluster marker (0xFFF7) before reading FAT. */
		fat2_mut[12] = 0xFF;
		fat2_mut[13] = 0xF7;
		CHECK(dev_read(1, FAT_SEC) == 0, "unit 1: re-read FAT with bad-cluster marker succeeds");
		memcpy(saved_root, part_sector(2, ROOT_SEC), PSEC);
		g_ram[DEV_BUF + 6] = 0x05;
		g_ram[DEV_BUF + 7] = 0xF0;
		g_ram[DEV_BUF + 8] = 0xFF;
		CHECK(dev_request(1, 8, DEV_BUF, 1, FAT_SEC) == 0,
		      "unit 1: WRITE of FAT12 sector succeeds");
		fat2 = part_sector(2, FAT_SEC);
		CHECK(fat2[0] == 0xFF && fat2[1] == 0xF7 &&
		      fat2[2] == 0xFF && fat2[3] == 0xFF &&
		      fat2[4] == 0x00 && fat2[5] == 0x03 &&
		      fat2[6] == 0xFF && fat2[7] == 0xFF &&
		      fat2[8] == 0x00 && fat2[9] == 0x05 &&
		      fat2[10] == 0xFF && fat2[11] == 0xFF &&
		      fat2[12] == 0xFF && fat2[13] == 0xF7,
		      "unit 1: FAT12 write converts back to big-endian FAT16 and preserves bad-cluster 0xFFF7");
		CHECK(memcmp(part_sector(2, ROOT_SEC), saved_root, PSEC) == 0,
		      "unit 1: FAT12 write does not overwrite adjacent sectors");
		CHECK(dev_read(1, FAT_SEC) == 0 &&
		      g_ram[DEV_BUF + 3] == 0x03 && g_ram[DEV_BUF + 4] == 0xF0 && g_ram[DEV_BUF + 5] == 0xFF &&
		      g_ram[DEV_BUF + 6] == 0x05 && g_ram[DEV_BUF + 7] == 0xF0 && g_ram[DEV_BUF + 8] == 0xFF,
		      "unit 1: reading FAT back retains cluster 2 -> 3 and cluster 4 -> 5 -> EOF");
		SASI_ClearDirtyFlag(SCSI_TARGET_SLOT(2));
	}

	CHECK(dev_read(1, 7) == 0 && memcmp(g_ram + DEV_BUF, part_sector(2, 7), PSEC) == 0,
	      "READ on unit 1 returns ID 2's partition sector 7");
	CHECK(dev_read(0, 7) == 0 && memcmp(g_ram + DEV_BUF, part_sector(0, 7), PSEC) == 0,
	      "READ on unit 0 returns ID 0's partition sector 7");

	memset(g_ram + DEV_BUF, 0x66, PSEC);
	CHECK(dev_request(1, 8, DEV_BUF, 1, 9) == 0, "WRITE on unit 1 succeeds");
	for (i = 0, same = 1; i < PSEC; i++) same &= part_sector(2, 9)[i] == 0x66;
	CHECK(same && part_sector(0, 9)[0] == 'S', "the write lands in ID 2's partition sector 9, not ID 0's");
	CHECK(SASI_IsDirty(SCSI_TARGET_SLOT(2)) && !SASI_IsDirty(0) && !SASI_IsDirty(SCSI_TARGET_SLOT(4)),
	      "the write dirties ID 2's slot (18) only");
	SASI_ClearDirtyFlag(SCSI_TARGET_SLOT(2));

	CHECK(dev_read(2, 7) != 0 && g_ram[PKT + 4] == 0x02, "a READ for unit 2 of 2 fails with not ready");
	CHECK(dev_request(2, 1, 0, 0, 0) != 0 && g_ram[PKT + 4] == 0x02, "a MEDIA CHECK for unit 2 of 2 fails with not ready");
	g_mounted[2] = 0;
	CHECK(dev_read(1, 7) != 0 && g_ram[PKT + 4] == 0x02, "unit 1 is not ready after ID 2 is ejected");
	CHECK(dev_read(0, 7) == 0 && memcmp(g_ram + DEV_BUF, part_sector(0, 7), PSEC) == 0,
	      "unit 0 still reads after ID 2 is ejected");
	g_mounted[2] = 1;

	/* Absolute raw sector writes (when absolute_sectors == 1) must write raw bytes at
	 * absolute offset rather than misclassifying sector 1 as partition-relative FAT. */
	{
		BYTE saved_part_fat[PSEC];
		BYTE *id2_buf = s_disk_image_buffer[HDD_BUFFER_INDEX(SCSI_TARGET_SLOT(2))];
		memcpy(saved_part_fat, part_sector(2, FAT_SEC), PSEC);
		/* Fresh INIT leaves absolute_sectors == -1 so reading 48 + ROOT_SEC (51) selects absolute mode. */
		boot_driver();
		CHECK(dev_request(0, 0, BRK_IN, 0, 0) == 0, "fresh INIT before absolute-mode check succeeds");
		CHECK(dev_read(1, 48 + ROOT_SEC) == 0, "unit 1: absolute READ of hidden+ROOT_SEC succeeds");
		memset(g_ram + DEV_BUF, 0xAB, PSEC);
		CHECK(dev_request(1, 8, DEV_BUF, 1, FAT_SEC) == 0,
		      "unit 1: absolute WRITE of raw sector 1 succeeds");
		CHECK(id2_buf[FAT_SEC * PSEC] == 0xAB && id2_buf[FAT_SEC * PSEC + PSEC - 1] == 0xAB,
		      "unit 1: absolute WRITE lands at raw image offset 1*PSEC");
		CHECK(memcmp(part_sector(2, FAT_SEC), saved_part_fat, PSEC) == 0,
		      "unit 1: absolute WRITE of sector 1 does not alter partition FAT");
		CHECK(dev_read(1, FAT_SEC) == 0 && g_ram[DEV_BUF] == 0xAB && g_ram[DEV_BUF + PSEC - 1] == 0xAB,
		      "unit 1: absolute READ of raw sector 1 returns raw bytes without FAT12 conversion");
		SASI_ClearDirtyFlag(SCSI_TARGET_SLOT(2));
	}
	g_mounted[4] = 0;
}

/* ---- X68SCSI1 header: the block count at +$0A ----
 * Human68k's FORMAT.X stores the disk's block count at +$0A in 512-byte
 * units. SxSI stores it in 1024-byte units, so on an SxSI disk the value is
 * half the 512-byte block count. Both put 512 at +$08 and the partition table
 * at LBA 4 ($800). Capacity and range checks come from the image size, so
 * every block of either disk stays reachable: nothing may use +$0A as the
 * disk's size, or an SxSI disk loses its second half. */
#define HDR_DISK_BLOCKS 256   /* 128 KB of 512-byte blocks */

/* mount() with a sector 0 header: signature sig8, 512 at +$08, hdrBlocks at
 * +$0A, and a partition table signature at LBA 4. */
static void mount_with_header(int id, const char *sig8, DWORD hdrBlocks)
{
	BYTE *img;

	mount(id, HDR_DISK_BLOCKS);
	img = s_disk_image_buffer[HDD_BUFFER_INDEX(SCSI_TARGET_SLOT(id))];
	memset(img, 0, BLOCK);
	memcpy(img, sig8, 8);
	put_be16(img + 8, BLOCK);
	put_be32(img + 0x0A, hdrBlocks);
	memset(img + 4 * BLOCK, 0, BLOCK);
	memcpy(img + 4 * BLOCK, "X68K", 4);
	SASI_ClearDirtyFlag(SCSI_TARGET_SLOT(id));
}

static void check_header_block_count(void)
{
	static const struct {
		const char *name;
		const char *sig8;
		DWORD hdrBlocks;
	} disks[] = {
		{ "FORMAT.X disk", "X68SCSI1", HDR_DISK_BLOCKS },           /* 512-byte units */
		{ "SxSI disk", "X68SCSI1", HDR_DISK_BLOCKS / 2 },           /* 1024-byte units */
		{ "SxSI disk ($00 68SCSI1)", "\0" "68SCSI1", HDR_DISK_BLOCKS / 2 },
	};
	const DWORD last = HDR_DISK_BLOCKS - 1;
	char msg[160];

	g_bus_mode = 1;
	for (size_t i = 0; i < sizeof(disks) / sizeof(disks[0]); i++) {
		const char *name = disks[i].name;
		const DWORD half = HDR_DISK_BLOCKS / 2;
		BYTE *img;

		mount_with_header(0, disks[i].sig8, disks[i].hdrBlocks);
		img = s_disk_image_buffer[HDD_BUFFER_INDEX(0)];

		CHECK(iocs(0x25, 0x25, 0, 0, 0, 0, BUF) == 0 && be32(BUF) == last && be32(BUF + 4) == BLOCK,
		      (snprintf(msg, sizeof(msg), "%s: READCAP reports all %u blocks of 512 bytes, not +$0A",
		                name, (unsigned int)HDR_DISK_BLOCKS), msg));
		CHECK(iocs(0x29, 0x29, 0, 12, 0, 0, BUF) == 0 &&
		      g_ram[BUF + 5] == 0 && g_ram[BUF + 6] == (BYTE)(HDR_DISK_BLOCKS >> 8) &&
		      g_ram[BUF + 7] == (BYTE)HDR_DISK_BLOCKS &&
		      g_ram[BUF + 10] == (BYTE)(BLOCK >> 8) && g_ram[BUF + 11] == (BYTE)BLOCK,
		      (snprintf(msg, sizeof(msg), "%s: MODESENSE reports all %u blocks of 512 bytes",
		                name, (unsigned int)HDR_DISK_BLOCKS), msg));

		CHECK(s_readext(half, 2, 0) == 0 &&
		      ram_holds_block(BUF, 0, half) && ram_holds_block(BUF + BLOCK, 0, half + 1),
		      (snprintf(msg, sizeof(msg), "%s: _S_READEXT reads LBA %u-%u in the second half",
		                name, (unsigned int)half, (unsigned int)(half + 1)), msg));
		CHECK(s_read(last, 1, 0) == 0 && ram_holds_block(BUF, 0, last),
		      (snprintf(msg, sizeof(msg), "%s: _S_READ reads the last block, LBA %u", name, (unsigned int)last), msg));
		CHECK(s_readext(last, 2, 0) == NO_DEVICE,
		      (snprintf(msg, sizeof(msg), "%s: _S_READEXT running past the end of the image fails", name), msg));

		memset(g_ram + BUF, 0x6B, BLOCK);
		CHECK(iocs(0x27, 0x27, last - 1, 1, 0, 1, BUF) == 0 &&
		      img[(last - 1) * BLOCK] == 0x6B && img[(last - 1) * BLOCK + BLOCK - 1] == 0x6B &&
		      img[last * BLOCK] == 'B' && SASI_IsDirty(0),
		      (snprintf(msg, sizeof(msg), "%s: _S_WRITEEXT writes LBA %u in the second half",
		                name, (unsigned int)(last - 1)), msg));
		SASI_ClearDirtyFlag(0);

		CHECK(select_id(0) == 0, (snprintf(msg, sizeof(msg), "%s: SELECT of ID 0 answers", name), msg));
		{
			BYTE cdb[10] = { 0x25 };
			cmdout(cdb, 10);
			CHECK(datain(8) == 0 && be32(BUF) == last && be32(BUF + 4) == BLOCK,
			      (snprintf(msg, sizeof(msg), "%s: CDB READ CAPACITY reports last LBA %u",
			                name, (unsigned int)last), msg));
		}
		read10(last, 1);
		CHECK(datain(BLOCK) == 0 && ram_holds_block(BUF, 0, last),
		      (snprintf(msg, sizeof(msg), "%s: CDB READ(10) reads the last block", name), msg));
	}
	mount(0, 128);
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

	/* Ejecting a selected data target before DATAOUT/DATAIN must fail without touching ID 0. */
	for (int slot = 0; slot < HDD_IMAGE_SLOTS; slot++) SASI_ClearDirtyFlag(slot);
	CHECK(select_id(4) == 0, "SELECT of ID 4 before eject answers");
	write10(2, 1);
	g_mounted[4] = 0;
	memset(g_ram + BUF, 0xEE, BLOCK);
	CHECK(dataout(BLOCK) == NO_DEVICE &&
	      s_disk_image_buffer[HDD_BUFFER_INDEX(0)][2 * BLOCK] == 'B' &&
	      !SASI_IsDirty(0),
	      "DATAOUT after ejecting selected ID 4 fails without writing or dirtying ID 0");
	CHECK(datain(BLOCK) == NO_DEVICE,
	      "DATAIN after ejecting selected ID 4 fails instead of falling back to ID 0");
	g_mounted[4] = 1;

	/* Replacing a selected target's image between CMDOUT and DATAOUT must also fail
	 * so the stale WRITE does not corrupt the newly mounted image. */
	for (int slot = 0; slot < HDD_IMAGE_SLOTS; slot++) SASI_ClearDirtyFlag(slot);
	CHECK(select_id(4) == 0, "SELECT of ID 4 before replacement answers");
	write10(2, 1);
	mount(4, 32 + 16 * 4);  /* replaces buffer & bumps SASI_HDDGeneration while ID 4 stays mounted */
	SASI_ClearDirtyFlag(SCSI_TARGET_SLOT(4));
	memset(g_ram + BUF, 0xCC, BLOCK);
	CHECK(dataout(BLOCK) == NO_DEVICE &&
	      s_disk_image_buffer[HDD_BUFFER_INDEX(SCSI_TARGET_SLOT(4))][2 * BLOCK] == 'B' &&
	      !SASI_IsDirty(SCSI_TARGET_SLOT(4)),
	      "DATAOUT after replacing selected ID 4 fails without writing or dirtying new image");

	/* A 1024-byte-block data target uses 1024-byte blocks across CDB READ CAPACITY / READ(10) / WRITE(10). */
	{
		const DWORD blk1024 = 1024;
		const DWORD nblocks = 16;
		BYTE *img = SASI_HDDReplaceBuffer(SCSI_TARGET_SLOT(1), (long)(nblocks * blk1024));
		BYTE cdb[10] = { 0x25 };
		memset(img, 0, nblocks * blk1024);
		memcpy(img, "X68SCSI1", 8);
		img[8] = 0x04;
		img[9] = 0x00;  /* 1024 bytes/block */
		img[1 * blk1024] = 0xA1;
		img[1 * blk1024 + 512] = 0xA2;
		img[512] = 0x55;  /* must NOT be read for LBA 1 */
		g_mounted[1] = 1;
		SASI_ClearDirtyFlag(SCSI_TARGET_SLOT(1));
		SASI_ClearDirtyFlag(0);

		CHECK(select_id(1) == 0, "SELECT of 1024B-block ID 1 answers");
		cmdout(cdb, 10);
		CHECK(datain(8) == 0 && be32(BUF) == nblocks - 1 && be32(BUF + 4) == blk1024,
		      "CDB READ CAPACITY on 1024B-block ID 1 reports 1024-byte blocks and matching last LBA");
		read10(1, 1);
		memset(g_ram + BUF, 0, blk1024);
		CHECK(datain(blk1024) == 0 && g_ram[BUF] == 0xA1 && g_ram[BUF + 512] == 0xA2,
		      "CDB READ(10) LBA 1 on 1024B-block ID 1 reads byte offset 1024, not 512");
		write10(2, 1);
		memset(g_ram + BUF, 0x7E, blk1024);
		CHECK(dataout(blk1024) == 0 &&
		      img[2 * blk1024] == 0x7E && img[2 * blk1024 + 1023] == 0x7E &&
		      img[1 * blk1024] == 0xA1 &&
		      SASI_IsDirty(SCSI_TARGET_SLOT(1)) && !SASI_IsDirty(0),
		      "CDB WRITE(10) LBA 2 on 1024B-block ID 1 writes byte offset 2048");
		SASI_ClearDirtyFlag(SCSI_TARGET_SLOT(1));
		mount(1, 32 + 16 * 1);
	}

	/* An ejected data disk stops answering. */
	g_mounted[2] = 0;
	CHECK(iocs(0x20, 0x20, 0, 36, 2, 0, BUF) == NO_DEVICE, "INQUIRY on ejected ID 2 finds no device");
	CHECK(s_read(5, 1, 2) == 0 && ram_holds_block(BUF, 0, 5), "_S_READ d4=2 after the eject reads ID 0 as before");
	g_mounted[2] = 1;

	/* SCSI-U keeps its single target: d4 never selects an image there. */
	g_bus_mode = 2;
	CHECK(s_read(5, 1, 2) != 0 && !ram_holds_block(BUF, 2, 5), "SCSI-U: _S_READ d4=2 does not read ID 2's image");
	g_bus_mode = 1;

	check_block_driver_one_unit();
	check_block_driver_two_units();
	check_header_block_count();

	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("all tests passed\n");
	return 0;
}
