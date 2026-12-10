/*
 * HDD image write-back in sasi.c (SASI_HDDBind / SASI_HDDSave /
 * SASI_HDDReplaceBuffer). The buffer is only written to the file it was read
 * from, only when the guest wrote to it, and never into a file of another
 * size; replacing the buffer saves the old image's writes first.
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

void IRQH_IRQCallBack(BYTE irq) { (void)irq; }
void IRQH_Int(BYTE irq, void *handler) { (void)irq; (void)handler; }
void StatBar_HDD(int sw) { (void)sw; }
DWORD GetTickCount(void) { return 0; }
int Keyboard_IsOPT1HeldThroughReset(void) { return 0; }
int SCSI_IsBlankImageMounted(void) { return 0; }
int SCSI_HasBootActivity(void) { return 0; }
void SCSI_LogText(const char *text) { (void)text; }
void SCSI_InjectBoot(void) {}
int X68000_GetStorageBusMode(void) { return 1; }
int X68000_IsSCSIBootPending(void) { return 0; }
int X68000_SCSI_IsMounted(int host, int id) { (void)host; (void)id; return 1; }
int FDD_IsMounted(int drv) { (void)drv; return 0; }

static int failures = 0;

#define CHECK(cond, msg) do { \
	if (cond) printf("PASS: %s\n", msg); \
	else { printf("FAIL: %s\n", msg); failures++; } \
} while (0)

#define IMG_SIZE 4096

static void make_file(char *path, BYTE fill, long size)
{
	strcpy(path, "/tmp/mpx68k_hddsave_XXXXXX");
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

static long file_size(const char *path)
{
	FILE *fp = fopen(path, "rb");
	long size;
	if (!fp) return -1;
	fseek(fp, 0, SEEK_END);
	size = ftell(fp);
	fclose(fp);
	return size;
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

/* Mounts path the way the app does: read it into a fresh buffer, then bind. */
static void mount(const char *path)
{
	long size = file_size(path);
	BYTE *buf = SASI_HDDReplaceBuffer(0, size);
	FILE *fp = fopen(path, "rb");
	if (fread(buf, 1, (size_t)size, fp) != (size_t)size) printf("short read\n");
	fclose(fp);
	SASI_HDDBind(0, path);
}

static void guest_write(BYTE value)
{
	memset(s_disk_image_buffer[4], value, (size_t)s_disk_image_buffer_size[4]);
	SASI_SetDirtyFlag(0);
}

int main(void)
{
	char a[64], b[64], c[64], gone[64];

	make_file(a, 0xAA, IMG_SIZE);
	make_file(b, 0xBB, IMG_SIZE);
	make_file(c, 0xCC, IMG_SIZE * 2);

	/* Nothing written by the guest: nothing is saved. */
	mount(a);
	CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_CLEAN, "unchanged image is not saved");
	CHECK(file_is(a, 0xAA), "unchanged image file untouched");

	/* Guest writes are saved in place to the file the image came from. */
	guest_write(0x11);
	CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_OK, "written image is saved");
	CHECK(file_is(a, 0x11) && file_size(a) == IMG_SIZE, "saved in place, same size");
	CHECK(!SASI_IsDirty(0), "save clears the dirty flag");

	/* A machine reset does not drop unsaved writes. */
	guest_write(0x22);
	SASI_Init();
	CHECK(SASI_IsDirty(0), "SASI_Init keeps the dirty flag");

	/* Loading the next image saves the old one's writes to the old file
	 * first; the half-read new buffer belongs to no file until mounted. */
	{
		BYTE *buf = SASI_HDDReplaceBuffer(0, IMG_SIZE);
		CHECK(file_is(a, 0x22), "replacing the buffer saves pending writes to the old file");
		memset(buf, 0xBB, IMG_SIZE / 2);           /* partly read */
		memset(buf + IMG_SIZE / 2, 0x00, IMG_SIZE / 2);
		SASI_SetDirtyFlag(0);                       /* a guest write meanwhile */
		CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_UNBOUND, "buffer being loaded is not saved");
		CHECK(file_is(a, 0x22), "old file not overwritten with the next image");
		SASI_HDDBind(0, b);
	}
	CHECK(!SASI_IsDirty(0), "a new buffer starts clean");

	/* Ejected: the buffer belongs to no file any more. */
	mount(b);
	SASI_HDDUnbind(0);
	guest_write(0x33);
	CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_UNBOUND, "ejected image is not saved");
	CHECK(file_is(b, 0xBB), "ejected image file untouched");

	/* A file of another size is not this image: refuse, keep the writes. */
	mount(a);
	SASI_HDDBind(0, c);              /* bound to a file of the wrong size */
	guest_write(0x44);
	CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_FAILED, "size mismatch is refused");
	CHECK(file_is(c, 0xCC) && file_size(c) == IMG_SIZE * 2, "mismatched file untouched");
	CHECK(SASI_IsDirty(0), "refused save keeps the writes pending");

	/* A missing file is not created. */
	strcpy(gone, a);
	strcat(gone, ".gone");
	SASI_HDDBind(0, gone);
	CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_FAILED, "missing file is refused");
	CHECK(access(gone, F_OK) != 0, "missing file is not created");

	/* Loading another image while those writes cannot be saved is refused:
	 * the buffer, its binding and its writes stay as they were. */
	{
		BYTE *before = s_disk_image_buffer[4];
		long before_size = s_disk_image_buffer_size[4];
		CHECK(SASI_HDDReplaceBuffer(0, IMG_SIZE) == NULL, "replace refused when pending writes cannot be saved");
		CHECK(s_disk_image_buffer[4] == before && s_disk_image_buffer_size[4] == before_size,
		      "refused replace keeps the old buffer");
		CHECK(before[0] == 0x44 && SASI_IsDirty(0), "refused replace keeps the writes pending");
		CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_FAILED, "refused replace keeps the binding");
	}

	/* Ejecting gives the writes up; the next load goes ahead. */
	SASI_HDDUnbind(0);
	CHECK(SASI_HDDReplaceBuffer(0, IMG_SIZE) != NULL, "replace goes ahead after eject");
	CHECK(!SASI_IsDirty(0), "replaced buffer starts clean");

	/* Reopening the same image after an intervening save (so commit sees CLEAN)
	 * must keep the authoritative live buffer instead of installing stale staged bytes. */
	{
		struct stat st;
		BYTE *stale_staged;
		mount(a);
		CHECK(stat(a, &st) == 0, "stat image a succeeds");
		stale_staged = SASI_HDDAllocStagingBuffer(IMG_SIZE);
		CHECK(stale_staged != NULL, "alloc stale staging buffer succeeds");
		memset(stale_staged, 0x22, IMG_SIZE);  /* snapshot before guest write */
		guest_write(0x99);                     /* guest writes after staging */
		CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_OK, "intervening save flushes guest write");
		CHECK(!SASI_IsDirty(0), "slot is clean after intervening save");
		CHECK(SASI_HDDCommitImage(0, stale_staged, IMG_SIZE, a, 1,
		                          (unsigned long long)st.st_dev, (unsigned long long)st.st_ino) == 1,
		      "same-image commit after intervening save succeeds");
		CHECK(s_disk_image_buffer[4][0] == 0x99,
		      "live buffer keeps freshly saved byte 0x99 instead of stale staged 0x22");

		/* Replacing path a externally with a same-sized file having a new inode while
		 * clean must install the new staged bytes instead of retaining the old buffer. */
		{
			char tmp_replace[256];
			struct stat st_new;
			BYTE *new_staged;
			make_file(tmp_replace, 0x77, IMG_SIZE);
			CHECK(rename(tmp_replace, a) == 0, "replace image a with a new inode");
			CHECK(stat(a, &st_new) == 0 && st_new.st_ino != st.st_ino,
			      "replaced image a has a distinct inode");
			new_staged = SASI_HDDAllocStagingBuffer(IMG_SIZE);
			CHECK(new_staged != NULL, "alloc replacement staging buffer succeeds");
			memset(new_staged, 0x77, IMG_SIZE);
			CHECK(SASI_HDDCommitImage(0, new_staged, IMG_SIZE, a, 1,
			                          (unsigned long long)st_new.st_dev,
			                          (unsigned long long)st_new.st_ino) == 1,
			      "commit of externally replaced inode succeeds");
			CHECK(s_disk_image_buffer[4][0] == 0x77,
			      "live buffer installs new inode bytes 0x77 instead of retaining old 0x99");
			guest_write(0x88);
			CHECK(SASI_HDDSave(0) == SASI_HDD_SAVE_OK && file_is(a, 0x88),
			      "saving after new-inode commit writes to the new inode");
		}
	}

	SASI_HDDUnbind(0);
	unlink(a);
	unlink(b);
	unlink(c);
	free(s_disk_image_buffer[4]);

	if (failures) {
		printf("%d check(s) failed\n", failures);
		return 1;
	}
	printf("all tests passed\n");
	return 0;
}
