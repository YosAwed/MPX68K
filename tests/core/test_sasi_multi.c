/*
 * Multiple SASI HDD slots (HD0-HD15, slot = ID * 2 + unit) in sasi.c, driven
 * through the SASI register interface. In SASI bus mode every slot has its
 * own image, dirty flag and write-back file; in the SCSI bus modes every
 * SASI ID resolves to slot 0.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common.h"
#include "prop.h"
#include "ioc.h"
#include "sasi.h"

Win68Conf Config;
BYTE IOC_IntStat;
BYTE IOC_IntVect;
BYTE *s_disk_image_buffer[DISK_IMAGE_BUFFER_COUNT];
long s_disk_image_buffer_size[DISK_IMAGE_BUFFER_COUNT];

extern BYTE SASI_Phase;
extern BYTE SASI_Stat;

static int g_bus_mode = 0;

void IRQH_IRQCallBack(BYTE irq) { (void)irq; }
void IRQH_Int(BYTE irq, void *handler) { (void)irq; (void)handler; }
void StatBar_HDD(int sw) { (void)sw; }
DWORD GetTickCount(void) { return 0; }
int Keyboard_IsOPT1HeldThroughReset(void) { return 0; }
int SCSI_IsBlankImageMounted(void) { return 0; }
int SCSI_HasBootActivity(void) { return 0; }
void SCSI_LogText(const char *text) { (void)text; }
void SCSI_InjectBoot(void) {}
int X68000_GetStorageBusMode(void) { return g_bus_mode; }
int X68000_IsSCSIBootPending(void) { return 0; }
int X68000_SCSI_IsMounted(int host, int id) { (void)host; (void)id; return 1; }
int FDD_IsMounted(int drv) { (void)drv; return 0; }

static int failures = 0;

#define CHECK(cond, msg) do { \
	if (cond) printf("PASS: %s\n", msg); \
	else { printf("FAIL: %s\n", msg); failures++; } \
} while (0)

#define SECTOR 256
#define IMG_SIZE (SECTOR * 16)
#define DATA_PORT 0xe96001
#define STATUS_PORT 0xe96003
#define RESET_PORT 0xe96005
#define SELECT_PORT 0xe96007

static char g_paths[SASI_HDD_SLOTS][64];

static void make_file(char *path, BYTE fill, long size)
{
	strcpy(path, "/tmp/mpx68k_sasimulti_XXXXXX");
	int fd = mkstemp(path);
	BYTE buf[IMG_SIZE];
	memset(buf, fill, sizeof(buf));
	while (size > 0) {
		long n = size < (long)sizeof(buf) ? size : (long)sizeof(buf);
		if (write(fd, buf, (size_t)n) != n) break;
		size -= n;
	}
	close(fd);
}

/* 1 when every byte of the file is fill. */
static int file_is(const char *path, BYTE fill)
{
	FILE *fp = fopen(path, "rb");
	int c, ok = 1;
	if (!fp) return 0;
	while ((c = fgetc(fp)) != EOF) {
		if (c != fill) { ok = 0; break; }
	}
	fclose(fp);
	return ok;
}

/* Mounts a fresh image of size bytes filled with fill into slot, the way the
 * app does: replace the buffer, read the file into it, set the path, bind. */
static void mount(int slot, BYTE fill, long size)
{
	BYTE *buf;
	make_file(g_paths[slot], fill, size);
	buf = SASI_HDDReplaceBuffer(slot, size);
	memset(buf, fill, (size_t)size);
	strcpy(Config.HDImage[slot], g_paths[slot]);
	SASI_HDDBind(slot, g_paths[slot]);
}

/* Selects id and issues a 6-byte command; returns the phase after it. */
static int command(int id, int unit, BYTE op, DWORD lba, BYTE blocks)
{
	SASI_Write(RESET_PORT, 0);
	SASI_Write(SELECT_PORT, (BYTE)(1 << id));
	if (SASI_Phase != 1) return SASI_Phase;
	SASI_Write(STATUS_PORT, 0);
	SASI_Write(DATA_PORT, op);
	SASI_Write(DATA_PORT, (BYTE)((unit << 5) | ((lba >> 16) & 0x1f)));
	SASI_Write(DATA_PORT, (BYTE)(lba >> 8));
	SASI_Write(DATA_PORT, (BYTE)lba);
	SASI_Write(DATA_PORT, blocks);
	SASI_Write(DATA_PORT, 0);
	return SASI_Phase;
}

/* READ(6) of one sector; 1 when the whole sector is fill. */
static int read_sector_is(int id, int unit, DWORD lba, BYTE fill)
{
	int ok = 1;
	if (command(id, unit, 0x08, lba, 1) != 3) return 0;
	for (int i = 0; i < SECTOR; i++) {
		if (SASI_Read(DATA_PORT) != fill) ok = 0;
	}
	return ok;
}

static void write_sector(int id, int unit, DWORD lba, BYTE fill)
{
	command(id, unit, 0x0a, lba, 1);
	for (int i = 0; i < SECTOR; i++) SASI_Write(DATA_PORT, fill);
}

static void unmount_all(void)
{
	for (int slot = 0; slot < SASI_HDD_SLOTS; slot++) {
		SASI_HDDUnbind(slot);
		Config.HDImage[slot][0] = '\0';
		SASI_ClearDirtyFlag(slot);
		if (g_paths[slot][0]) {
			unlink(g_paths[slot]);
			g_paths[slot][0] = '\0';
		}
	}
}

int main(void)
{
	memset(&Config, 0, sizeof(Config));
	SASI_Init();

	/* Each slot answers with its own image. */
	g_bus_mode = 0;
	mount(0, 0x10, IMG_SIZE);
	mount(1, 0x21, IMG_SIZE);
	mount(2, 0x32, IMG_SIZE);
	CHECK(read_sector_is(0, 0, 0, 0x10), "slot 0 (ID 0 unit 0) reads its own data");
	CHECK(read_sector_is(0, 1, 0, 0x21), "slot 1 (ID 0 unit 1) reads its own data");
	CHECK(read_sector_is(1, 0, 0, 0x32), "slot 2 (ID 1 unit 0) reads its own data");

	/* An ID with no mounted slot does not answer selection. */
	CHECK(command(3, 0, 0x00, 0, 0) == 0, "ID 3 with nothing mounted gets no response");
	CHECK(command(1, 0, 0x00, 0, 0) == 4, "ID 1 with slot 2 mounted answers");
	command(1, 1, 0x00, 0, 0);            /* unit 1 of ID 1: slot 3, empty */
	CHECK(SASI_Phase == 4 && SASI_Stat == 0x02, "empty unit of an answering ID reports not ready");

	/* A path with no image behind it is not a mounted slot. */
	strcpy(Config.HDImage[6], "/tmp/nonexistent.hdf");
	CHECK(command(3, 0, 0x00, 0, 0) == 0, "a path without a buffer does not answer selection");
	Config.HDImage[6][0] = '\0';

	/* READ CAPACITY reports the real size of slots past the old 5 entries. */
	unmount_all();
	mount(7, 0x77, SECTOR * 12);
	CHECK(command(3, 1, 0x25, 0, 0) == 3, "READ CAPACITY on slot 7 starts a data phase");
	{
		BYTE cap[8];
		for (int i = 0; i < 8; i++) cap[i] = SASI_Read(DATA_PORT);
		CHECK(cap[0] == 0 && cap[1] == 0 && cap[2] == 0 && cap[3] == 11, "slot 7 reports last LBA 11");
		CHECK(cap[6] == 0x01 && cap[7] == 0x00, "slot 7 reports 256-byte blocks");
	}
	unmount_all();
	mount(15, 0x0f, SECTOR * 8);
	CHECK(command(7, 1, 0x25, 0, 0) == 3, "READ CAPACITY on slot 15 starts a data phase");
	{
		BYTE cap[4];
		for (int i = 0; i < 4; i++) cap[i] = SASI_Read(DATA_PORT);
		CHECK(cap[3] == 7, "slot 15 reports last LBA 7");
	}

	/* A write dirties only its slot, and a save writes only that file. */
	unmount_all();
	mount(0, 0xA0, IMG_SIZE);
	mount(1, 0xA1, IMG_SIZE);
	mount(2, 0xA2, IMG_SIZE);
	write_sector(1, 0, 0, 0x55);
	CHECK(SASI_IsDirty(2) && !SASI_IsDirty(0) && !SASI_IsDirty(1), "WRITE(6) to slot 2 dirties only slot 2");
	CHECK(SASI_HDDSaveAll() == SASI_HDD_SAVE_OK, "saving all writes the dirty slot");
	{
		FILE *fp = fopen(g_paths[2], "rb");
		BYTE sector[SECTOR];
		CHECK(fp && fread(sector, 1, SECTOR, fp) == SECTOR && sector[0] == 0x55 && sector[SECTOR - 1] == 0x55,
		      "slot 2's file holds the written sector");
		if (fp) fclose(fp);
	}
	CHECK(file_is(g_paths[0], 0xA0) && file_is(g_paths[1], 0xA1), "other slots' files are untouched");
	CHECK(!SASI_IsDirty(2), "the save clears slot 2's dirty flag");

	/* Replacing slot N's buffer saves slot N's writes and leaves the others. */
	write_sector(1, 0, 1, 0x66);
	write_sector(0, 1, 1, 0x77);
	CHECK(SASI_IsDirty(1) && SASI_IsDirty(2), "slots 1 and 2 both have pending writes");
	{
		BYTE *buf = SASI_HDDReplaceBuffer(2, IMG_SIZE);
		FILE *fp = fopen(g_paths[2], "rb");
		BYTE sector[SECTOR];
		CHECK(buf != NULL, "replacing slot 2's buffer succeeds");
		CHECK(fp && fseek(fp, SECTOR, SEEK_SET) == 0 && fread(sector, 1, SECTOR, fp) == SECTOR && sector[0] == 0x66,
		      "replacing slot 2's buffer saved slot 2's pending write");
		if (fp) fclose(fp);
		CHECK(!SASI_IsDirty(2), "the replaced slot starts clean");
		CHECK(SASI_IsDirty(1), "the other slot keeps its pending write");
		CHECK(s_disk_image_buffer[HDD_BUFFER_INDEX(1)][SECTOR] == 0x77, "the other slot's buffer is untouched");
	}
	CHECK(file_is(g_paths[0], 0xA0), "slot 0's file is untouched by the replace");

	/* Ejecting one slot leaves the others bound. */
	SASI_HDDUnbind(1);
	CHECK(SASI_HDDSave(1) == SASI_HDD_SAVE_UNBOUND, "an unbound slot is not saved");
	write_sector(0, 0, 3, 0x88);
	CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_OK, "slot 0 is still bound and saves");

	/* Ejecting a unit whose sibling is mounted must reject READ/WRITE on the ejected unit. */
	unmount_all();
	mount(0, 0xE0, IMG_SIZE);
	mount(1, 0xE1, IMG_SIZE);
	/* Simulate X68000_EjectHDD(1): clears path & binding while keeping buffer allocated. */
	Config.HDImage[1][0] = '\0';
	SASI_HDDUnbind(1);
	CHECK(read_sector_is(0, 0, 0, 0xE0), "sibling HD0 still reads after HD1 is ejected");
	CHECK(command(0, 1, 0x08, 0, 1) == 4 && SASI_Read(DATA_PORT) == 0x02,
	      "READ(6) on ejected HD1 fails with check condition");
	CHECK(command(0, 1, 0x0a, 0, 1) == 4 && SASI_Read(DATA_PORT) == 0x02,
	      "WRITE(6) on ejected HD1 fails with check condition");
	CHECK(!SASI_IsDirty(1), "rejected WRITE(6) on ejected HD1 does not dirty slot 1");

	/* Duplicate writable mounts of the same file (including symlinks) are refused. */
	unmount_all();
	mount(0, 0xB0, IMG_SIZE);
	{
		char alias[80];
		snprintf(alias, sizeof(alias), "%s.link", g_paths[0]);
		unlink(alias);
		CHECK(symlink(g_paths[0], alias) == 0, "create symlink alias to slot 0 image");
		CHECK(SASI_HDDOwningSlot(1, g_paths[0]) == 0, "same path reports owning slot 0");
		CHECK(SASI_HDDOwningSlot(1, alias) == 0, "symlink alias reports owning slot 0");
		CHECK(SASI_HDDOwningSlot(0, alias) == -1, "re-checking owning slot itself is allowed");
		SASI_HDDReplaceBuffer(1, IMG_SIZE);
		CHECK(SASI_HDDBind(1, g_paths[0]) == 0, "binding identical path to slot 1 is refused");
		CHECK(SASI_HDDBind(1, alias) == 0, "binding symlink alias to slot 1 is refused");
		CHECK(SASI_HDDBind(0, g_paths[0]) == 1, "re-binding slot 0 to its own path succeeds");
		unlink(alias);
	}

	/* SASI_HDDSaveAll saves multiple dirty slots, and continues past a failed slot. */
	unmount_all();
	mount(0, 0x90, IMG_SIZE);
	mount(2, 0x92, IMG_SIZE);
	write_sector(0, 0, 0, 0x31);
	write_sector(1, 0, 0, 0x32);
	CHECK(SASI_IsDirty(0) && SASI_IsDirty(2), "slots 0 and 2 are both dirty");
	CHECK(SASI_HDDSaveAll() == SASI_HDD_SAVE_OK, "SASI_HDDSaveAll saves two dirty slots");
	{
		FILE *fp0 = fopen(g_paths[0], "rb");
		FILE *fp2 = fopen(g_paths[2], "rb");
		BYTE s0[SECTOR], s2[SECTOR];
		CHECK(fp0 && fread(s0, 1, SECTOR, fp0) == SECTOR && s0[0] == 0x31, "slot 0 file updated by SASI_HDDSaveAll");
		CHECK(fp2 && fread(s2, 1, SECTOR, fp2) == SECTOR && s2[0] == 0x32, "slot 2 file updated by SASI_HDDSaveAll");
		if (fp0) fclose(fp0);
		if (fp2) fclose(fp2);
	}
	CHECK(!SASI_IsDirty(0) && !SASI_IsDirty(2), "SASI_HDDSaveAll clears both dirty flags");

	write_sector(0, 0, 1, 0x41);
	write_sector(1, 0, 1, 0x42);
	unlink(g_paths[0]); /* force slot 0 save to fail while slot 2 can still save */
	CHECK(SASI_HDDSaveAll() == SASI_HDD_SAVE_FAILED, "SASI_HDDSaveAll returns FAILED when one slot fails");
	CHECK(SASI_IsDirty(0), "failed slot 0 keeps its dirty flag");
	CHECK(!SASI_IsDirty(2), "healthy slot 2 still saves and clears its dirty flag");
	{
		FILE *fp2 = fopen(g_paths[2], "rb");
		BYTE s2[SECTOR];
		CHECK(fp2 && fseek(fp2, SECTOR, SEEK_SET) == 0 && fread(s2, 1, SECTOR, fp2) == SECTOR && s2[0] == 0x42,
		      "healthy slot 2 file updated despite slot 0 failure");
		if (fp2) fclose(fp2);
	}

	/* SASI_HDDSaveAll treats a dirty unbound slot as failure until cleared. */
	unmount_all();
	mount(1, 0xD1, IMG_SIZE);
	write_sector(0, 1, 0, 0x7E);
	SASI_HDDUnbind(1);
	CHECK(SASI_HDDSave(1) == SASI_HDD_SAVE_UNBOUND, "dirty unbound slot returns UNBOUND");
	CHECK(SASI_HDDSaveAll() == SASI_HDD_SAVE_FAILED, "SASI_HDDSaveAll fails when a dirty slot has no binding");
	SASI_ClearDirtyFlag(1);
	CHECK(SASI_HDDSaveAll() == SASI_HDD_SAVE_CLEAN, "clearing dirty flag on discard restores clean SaveAll");

	/* Atomic staged commit refuses duplicates without disturbing the live slot. */
	unmount_all();
	mount(0, 0xA0, IMG_SIZE);
	mount(1, 0xA1, IMG_SIZE);
	{
		BYTE *live1 = s_disk_image_buffer[HDD_BUFFER_INDEX(1)];
		BYTE *staged = SASI_HDDAllocStagingBuffer(IMG_SIZE);
		memset(staged, 0xCC, IMG_SIZE);
		CHECK(SASI_HDDCommitImage(1, staged, IMG_SIZE, g_paths[0], 0, 0, 0) == 0,
		      "staged commit refuses file already owned by slot 0");
		CHECK(s_disk_image_buffer[HDD_BUFFER_INDEX(1)] == live1 && live1[0] == 0xA1,
		      "refused staged commit leaves live slot 1 buffer intact");
		SASI_HDDFreeStagingBuffer(staged);
	}

	/* Reopening the same image into the same slot while dirty preserves pending writes. */
	unmount_all();
	mount(1, 0x30, IMG_SIZE);
	write_sector(0, 1, 0, 0x71); /* live slot 1 has sector 0 = 0x71, file on disk still 0x30 */
	{
		BYTE *live1 = s_disk_image_buffer[HDD_BUFFER_INDEX(1)];
		BYTE *stale_staged = SASI_HDDAllocStagingBuffer(IMG_SIZE);
		memset(stale_staged, 0x30, IMG_SIZE); /* read from disk before flush */
		CHECK(SASI_HDDCommitImage(1, stale_staged, IMG_SIZE, g_paths[1], 0, 0, 0) == 1,
		      "reopening same dirty image into same slot succeeds");
		CHECK(s_disk_image_buffer[HDD_BUFFER_INDEX(1)] == live1 && live1[0] == 0x71,
		      "same-image remount keeps flushed live buffer instead of stale staged snapshot");
		CHECK(!SASI_IsDirty(1), "same-image remount flushed pending writes");
		write_sector(0, 1, 1, 0x72);
		CHECK(SASI_HDDSave(1) == SASI_HDD_SAVE_OK, "later save after same-image remount succeeds");
		{
			FILE *fp = fopen(g_paths[1], "rb");
			BYTE s0[SECTOR], s1[SECTOR];
			CHECK(fp && fread(s0, 1, SECTOR, fp) == SECTOR && fread(s1, 1, SECTOR, fp) == SECTOR &&
			      s0[0] == 0x71 && s1[0] == 0x72,
			      "file retains both earlier sector-0 write and later sector-1 write");
			if (fp) fclose(fp);
		}
	}

	/* Replacing a bound path with a hard link to another slot's file is refused on save. */
	unmount_all();
	mount(0, 0x60, IMG_SIZE);
	mount(2, 0x62, IMG_SIZE);
	write_sector(0, 0, 0, 0x99);
	unlink(g_paths[0]);
	CHECK(link(g_paths[2], g_paths[0]) == 0, "replace slot 0 path with hard link to slot 2 file");
	CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_FAILED, "save refuses when bound path inode changed");
	CHECK(SASI_IsDirty(0), "refused inode-mismatch save keeps slot 0 dirty");
	CHECK(file_is(g_paths[2], 0x62), "slot 2 file untouched after inode-mismatch save refusal");

	/* Ejecting and remounting a slot mid-WRITE must not write into the replacement image. */
	unmount_all();
	mount(0, 0x50, IMG_SIZE);
	mount(1, 0x51, IMG_SIZE);
	{
		char replacement[64];
		BYTE *staged;
		CHECK(command(0, 1, 0x0a, 0, 1) == 3, "WRITE(6) on HD1 enters data phase");
		for (int i = 0; i < SECTOR / 2; i++) {
			SASI_Write(DATA_PORT, 0xEE);
		}
		/* Simulate eject + mount of a different image in slot 1 mid-transfer. */
		make_file(replacement, 0x59, IMG_SIZE);
		Config.HDImage[1][0] = '\0';
		SASI_HDDUnbind(1);
		SASI_ClearDirtyFlag(1);
		staged = SASI_HDDAllocStagingBuffer(IMG_SIZE);
		memset(staged, 0x59, IMG_SIZE);
		CHECK(SASI_HDDCommitImage(1, staged, IMG_SIZE, replacement, 0, 0, 0) == 1,
		      "remount replacement image into HD1 mid-WRITE");
		strcpy(Config.HDImage[1], replacement);
		for (int i = SECTOR / 2; i < SECTOR; i++) {
			SASI_Write(DATA_PORT, 0xEE);
		}
		CHECK(SASI_Phase == 4 && SASI_Read(DATA_PORT) == 0x02,
		      "in-flight WRITE after HD1 remount ends with check condition");
		CHECK(!SASI_IsDirty(1), "replacement HD1 is not dirtied by stale WRITE");
		CHECK(s_disk_image_buffer[HDD_BUFFER_INDEX(1)][0] == 0x59,
		      "replacement HD1 buffer is untouched by stale WRITE");
		SASI_HDDUnbind(1);
		unlink(replacement);
	}

	/* The slots of SCSI IDs 1-6 follow the SASI slots and have their own
	 * write-back; past them slots are refused. */
	unmount_all();
	{
		int scsi6 = SCSI_TARGET_SLOT(6);
		char path[64];
		BYTE *buf;
		CHECK(SCSI_TARGET_SLOT(0) == 0, "SCSI ID 0 shares slot 0");
		CHECK(SCSI_TARGET_SLOT(1) == SASI_HDD_SLOTS && scsi6 == HDD_IMAGE_SLOTS - 1,
		      "SCSI IDs 1-6 take the slots after the SASI ones");
		make_file(path, 0xE6, IMG_SIZE);
		buf = SASI_HDDReplaceBuffer(scsi6, IMG_SIZE);
		CHECK(buf != NULL, "SCSI ID 6's slot takes a buffer");
		memset(buf, 0xE6, IMG_SIZE);
		SASI_HDDBind(scsi6, path);
		buf[0] = 0x5C;
		SASI_SetDirtyFlag(scsi6);
		CHECK(SASI_IsDirty(scsi6) && !SASI_IsDirty(0), "SCSI ID 6's slot has its own dirty flag");
		CHECK(SASI_HDDSaveAll() == SASI_HDD_SAVE_OK, "saving all saves SCSI ID 6's slot");
		{
			FILE *fp = fopen(path, "rb");
			CHECK(fp && fgetc(fp) == 0x5C, "SCSI ID 6's file holds its write");
			if (fp) fclose(fp);
		}
		SASI_HDDUnbind(scsi6);
		unlink(path);
		free(s_disk_image_buffer[HDD_BUFFER_INDEX(scsi6)]);
		s_disk_image_buffer[HDD_BUFFER_INDEX(scsi6)] = NULL;
	}
	CHECK(SASI_HDDReplaceBuffer(HDD_IMAGE_SLOTS, IMG_SIZE) == NULL, "slot 22 is out of range");
	CHECK(SASI_HDDReplaceBuffer(-1, IMG_SIZE) == NULL, "slot -1 is out of range");
	CHECK(SASI_IsDirty(HDD_IMAGE_SLOTS) == 0, "dirty flag of slot 22 reads clean");

	/* SCSI bus modes: every SASI ID and unit resolves to slot 0. */
	unmount_all();
	mount(0, 0xC0, IMG_SIZE);
	mount(5, 0xC5, IMG_SIZE);
	g_bus_mode = 1;
	CHECK(read_sector_is(0, 0, 0, 0xC0), "SCSI mode: ID 0 unit 0 reads slot 0");
	CHECK(read_sector_is(0, 1, 0, 0xC0), "SCSI mode: ID 0 unit 1 reads slot 0");
	CHECK(read_sector_is(2, 1, 0, 0xC0), "SCSI mode: ID 2 unit 1 (slot 5 in SASI mode) reads slot 0");
	CHECK(read_sector_is(7, 0, 0, 0xC0), "SCSI mode: ID 7 reads slot 0");
	write_sector(4, 1, 0, 0xD0);
	CHECK(SASI_IsDirty(0) && !SASI_IsDirty(5), "SCSI mode: a write through any ID dirties slot 0 only");
	g_bus_mode = 2;
	CHECK(read_sector_is(3, 0, 1, 0xC0), "SCSI-U mode: every ID resolves to slot 0 too");
	g_bus_mode = 0;
	CHECK(read_sector_is(2, 1, 0, 0xC5), "back in SASI mode slot 5 answers on ID 2 unit 1");

	unmount_all();
	for (int slot = 0; slot < SASI_HDD_SLOTS; slot++) {
		free(s_disk_image_buffer[HDD_BUFFER_INDEX(slot)]);
	}

	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("all tests passed\n");
	return 0;
}
