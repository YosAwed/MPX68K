// ---------------------------------------------------------------------------------------
//  SASI.C - Shugart Associates System Interface (SASI HDD)
// ---------------------------------------------------------------------------------------

#include "common.h"
#include "fileio.h"
#include "prop.h"
#include "status.h"
#include "../m68000/m68000.h"
#include "ioc.h"
#include "sasi.h"
#include "scsi.h"
#include "irqh.h"
#include "../x11/keyboard.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

char SASI_Name[16][MAX_PATH];
BYTE SASI_Buf[256];
BYTE SASI_Phase = 0;
DWORD SASI_Sector = 0;
DWORD SASI_Blocks = 0;
BYTE SASI_Cmd[6];
BYTE SASI_CmdPtr = 0;
WORD SASI_Device = 0;
BYTE SASI_Unit = 0;
short SASI_BufPtr = 0;
BYTE SASI_RW = 0;
BYTE SASI_Stat = 0;
BYTE SASI_Mes = 0;
BYTE SASI_Error = 0;
BYTE SASI_SenseStatBuf[4];
BYTE SASI_SenseStatPtr = 0;
WORD SASI_BufSize = 256;  // Current buffer size (256 for normal sectors, 8 for READ CAPACITY)

int        hddtrace = 0;
/*
 * SCSI boot intercept state machine (active only when WinX68k_Reset arms it
 * for SCSI / SCSI-U mode):
 *   DISARMED            - inactive (SASI mode, or boot already handed over)
 *   ARMED               - armed at reset; fires on the first SASI select
 *                         during IPL ROM init unless OPT.1 is held
 *   OPT1_WAIT_FDD       - OPT.1 was held at the IPL init SASI select; waiting
 *                         for the IPL ROM to attempt FDD 0-3 (virtual or
 *                         FLOPPY Ukun) in STD boot order
 *   OPT1_ARMED_POST_FDD - FDC has been accessed after SASI init; if FDD 0-3
 *                         fail and the IPL ROM falls through to SASI select,
 *                         inject SCSI HDD boot. Disarmed as soon as a floppy
 *                         boots (PC enters main memory, see SASI_NotifyCPUAt).
 */
enum {
	SASI_SCSI_INTERCEPT_DISARMED = 0,
	SASI_SCSI_INTERCEPT_ARMED = 1,
	SASI_SCSI_INTERCEPT_OPT1_WAIT_FDD = 2,
	SASI_SCSI_INTERCEPT_OPT1_ARMED_POST_FDD = 3
};
static int s_scsi_boot_intercept_state = SASI_SCSI_INTERCEPT_DISARMED;
int s_sasi_detected = 0;  /* Set to 1 after first SASI reset ($E96005) */

/* Per-access SASI register trace. Default OFF: the IPL ROM probe loop
 * polls $E96003 thousands of times per second; each log call does two
 * fopen/fclose pairs synchronously and pegs the main thread with file I/O,
 * which in turn starves the NSOpenPanel XPC handshake and manifests as a
 * beach-balled file picker in the Swift UI. Flip to 1 for SCSI/SASI debug. */
static int s_sasi_access_trace = 0;

void SASI_ArmSCSIBootIntercept(int arm)
{
	s_scsi_boot_intercept_state = arm ? SASI_SCSI_INTERCEPT_ARMED : SASI_SCSI_INTERCEPT_DISARMED;
}

void SASI_NotifyFDCAccess(void)
{
	if (s_scsi_boot_intercept_state == SASI_SCSI_INTERCEPT_OPT1_WAIT_FDD) {
		s_scsi_boot_intercept_state = SASI_SCSI_INTERCEPT_OPT1_ARMED_POST_FDD;
	}
}

// Main memory ends at $C00000 (12 MB). The IPL ROM runs only from ROM until
// it jumps to a boot sector it has read into RAM ($2000), so the first PC in
// main memory means a floppy has booted. Expansion ROMs ($EA0000, e.g. the
// SCSI ROM's init entry) and the rest of the I/O space do not count.
#define SASI_MAIN_MEMORY_END 0x00C00000U

void SASI_NotifyCPUAt(DWORD pc)
{
	if ((pc & 0x00FFFFFFU) >= SASI_MAIN_MEMORY_END) {
		return;
	}
	if (s_scsi_boot_intercept_state == SASI_SCSI_INTERCEPT_OPT1_WAIT_FDD ||
	    s_scsi_boot_intercept_state == SASI_SCSI_INTERCEPT_OPT1_ARMED_POST_FDD) {
		s_scsi_boot_intercept_state = SASI_SCSI_INTERCEPT_DISARMED;
	}
}

int SASI_IsReady(void)
{
	if ( (SASI_Phase==2)||(SASI_Phase==3)||(SASI_Phase==9) )
		return 1;
	else
		return 0;
}

extern int X68000_GetStorageBusMode(void);

// The slot a command on (device, unit) reads and writes. Only the SASI bus
// has one slot per device/unit pair. On the SCSI buses the image lives in
// slot 0 and every SASI device/unit mirrors it: Human68k builds that still
// probe SASI during late init must see the SCSI disk there.
static int SASI_ResolveSlot(int device, int unit)
{
	if (X68000_GetStorageBusMode() != 0) {
		return 0;
	}
	if (device < 0 || device >= 8 || unit < 0 || unit > 1) {
		return -1;
	}
	return device * 2 + unit;
}

static int SASI_IsSlotReady(int slot)
{
	if (slot < 0 || slot >= SASI_HDD_SLOTS) {
		return 0;
	}
	return Config.HDImage[slot][0] != '\0' &&
	       s_disk_image_buffer[HDD_BUFFER_INDEX(slot)] != NULL &&
	       s_disk_image_buffer_size[HDD_BUFFER_INDEX(slot)] > 0;
}

static BYTE s_Sasi_dirty_flag[HDD_IMAGE_SLOTS] = {0}; // Per-slot: buffer differs from its image file
static unsigned int s_hdd_generation[HDD_IMAGE_SLOTS] = {0}; // Incremented on bind/unbind/install
static int s_Sasi_slot = 0;                          // Slot of the command in progress
static unsigned int s_Sasi_cmd_generation = 0;       // Slot generation when command started

// Get number of sectors for specified slot
static DWORD SASI_GetSectorCount(int slot) {
	if (slot >= 0 && slot < SASI_HDD_SLOTS && s_disk_image_buffer_size[HDD_BUFFER_INDEX(slot)] > 0) {
		return (DWORD)s_disk_image_buffer_size[HDD_BUFFER_INDEX(slot)] / 256;  // 256 bytes per sector
	}
	return 0;
}

// Check if HDD has been modified since last save
BYTE SASI_IsDirty(int slot) {
	if (slot >= 0 && slot < HDD_IMAGE_SLOTS) {
		return s_Sasi_dirty_flag[slot];
	}
	return 0;
}

// Clear dirty flag after successful save
void SASI_ClearDirtyFlag(int slot) {
	if (slot >= 0 && slot < HDD_IMAGE_SLOTS) {
		s_Sasi_dirty_flag[slot] = 0;
	}
}

// Set dirty flag (called from SCSI IOCS write handler)
void SASI_SetDirtyFlag(int slot) {
	if (slot >= 0 && slot < HDD_IMAGE_SLOTS) {
		s_Sasi_dirty_flag[slot] = 1;
	}
}

// -----------------------------------------------------------------------
//   HDD image write-back
//
//   Slot n's image (SASI, or a SCSI target: see SCSI_TARGET_SLOT) lives in
//   s_disk_image_buffer[HDD_BUFFER_INDEX(n)]; guest writes go to that buffer
//   and are written back to the image file later. The buffer is bound to the
//   file it was read from when the image is mounted, and the binding ends as
//   soon as the buffer is replaced, so a save never writes one image's data
//   (or a half-read buffer) into another image's file. A save only happens
//   when the guest has written something to that slot.
// -----------------------------------------------------------------------
typedef struct {
	char  path[MAX_PATH];
	BYTE* buffer;
	long  size;
	int   has_identity;
	dev_t dev;
	ino_t ino;
	int   saved_since_bind;
} HddBinding;

static pthread_mutex_t s_hdd_save_lock = PTHREAD_MUTEX_INITIALIZER;
static HddBinding s_hdd_bound[HDD_IMAGE_SLOTS];

static void SASI_HDDClearBinding(int slot)
{
	s_hdd_bound[slot].path[0] = '\0';
	s_hdd_bound[slot].buffer = NULL;
	s_hdd_bound[slot].size = 0;
	s_hdd_bound[slot].has_identity = 0;
	s_hdd_bound[slot].dev = 0;
	s_hdd_bound[slot].ino = 0;
	s_hdd_bound[slot].saved_since_bind = 0;
	s_hdd_generation[slot]++;
}

static int SASI_RecordedIdentityMatches(const HddBinding* bound, int has_id, dev_t dev, ino_t ino, const char* path)
{
	struct stat sp;
	if (!bound || bound->path[0] == '\0' || !bound->has_identity) {
		return 0;
	}
	if (has_id) {
		return bound->dev == dev && bound->ino == ino;
	}
	if (path && path[0] != '\0' && stat(path, &sp) == 0) {
		return bound->dev == sp.st_dev && bound->ino == sp.st_ino;
	}
	return 0;
}

static int SASI_IdentityMatchesBinding(const HddBinding* bound, int has_id, dev_t dev, ino_t ino, const char* path)
{
	struct stat sb;
	struct stat sp;
	int have_sp = 0;
	if (!bound || bound->path[0] == '\0') {
		return 0;
	}
	if (has_id) {
		if (bound->has_identity && bound->dev == dev && bound->ino == ino) {
			return 1;
		}
		if (stat(bound->path, &sb) == 0 && sb.st_dev == dev && sb.st_ino == ino) {
			return 1;
		}
	}
	if (path && path[0] != '\0') {
		if (stat(path, &sp) == 0) {
			have_sp = 1;
			if (bound->has_identity && bound->dev == sp.st_dev && bound->ino == sp.st_ino) {
				return 1;
			}
		}
		if (have_sp && stat(bound->path, &sb) == 0) {
			return sb.st_dev == sp.st_dev && sb.st_ino == sp.st_ino;
		}
		if (strcmp(bound->path, path) == 0) {
			return 1;
		}
	}
	return 0;
}

static int SASI_HDDOwningSlotLocked(int exclude_slot, const char* path, int has_id, dev_t dev, ino_t ino)
{
	if ((!path || !path[0]) && !has_id) {
		return -1;
	}
	for (int other = 0; other < HDD_IMAGE_SLOTS; other++) {
		if (other == exclude_slot) {
			continue;
		}
		if (SASI_IdentityMatchesBinding(&s_hdd_bound[other], has_id, dev, ino, path)) {
			return other;
		}
	}
	return -1;
}

static int SASI_HDDSaveLocked(int slot)
{
	FILE* fp;
	struct stat st;
	long fileSize;
	size_t written;
	HddBinding* bound = &s_hdd_bound[slot];

	if (!s_Sasi_dirty_flag[slot]) {
		return SASI_HDD_SAVE_CLEAN;
	}
	if (bound->path[0] == '\0' || bound->buffer == NULL ||
	    bound->buffer != s_disk_image_buffer[HDD_BUFFER_INDEX(slot)] ||
	    bound->size != s_disk_image_buffer_size[HDD_BUFFER_INDEX(slot)] || bound->size <= 0) {
		return SASI_HDD_SAVE_UNBOUND;
	}
	// Overwrite in place: never create or truncate the file. A file that
	// is gone, replaced with another inode, or changed size is not the image
	// this buffer came from.
	fp = fopen(bound->path, "r+b");
	if (fp == NULL) {
		printf("SASI_HDDSave: cannot open %s for writing\n", bound->path);
		return SASI_HDD_SAVE_FAILED;
	}
	if (fstat(fileno(fp), &st) != 0) {
		printf("SASI_HDDSave: cannot stat open file %s - not saved\n", bound->path);
		fclose(fp);
		return SASI_HDD_SAVE_FAILED;
	}
	if (bound->has_identity && (st.st_dev != bound->dev || st.st_ino != bound->ino)) {
		printf("SASI_HDDSave: %s inode changed since mount - not saved\n", bound->path);
		fclose(fp);
		return SASI_HDD_SAVE_FAILED;
	}
	if (SASI_HDDOwningSlotLocked(slot, NULL, 1, st.st_dev, st.st_ino) >= 0) {
		printf("SASI_HDDSave: %s now points to another mounted slot's file - not saved\n", bound->path);
		fclose(fp);
		return SASI_HDD_SAVE_FAILED;
	}
	if (fseek(fp, 0, SEEK_END) != 0 || (fileSize = ftell(fp)) != bound->size || (long)st.st_size != bound->size) {
		printf("SASI_HDDSave: %s is not %ld bytes - not saved\n", bound->path, bound->size);
		fclose(fp);
		return SASI_HDD_SAVE_FAILED;
	}
	rewind(fp);
	// Clear the flag before copying: a guest write made during the copy
	// sets it again and is saved next time.
	s_Sasi_dirty_flag[slot] = 0;
	written = fwrite(bound->buffer, 1, (size_t)bound->size, fp);
	if (fclose(fp) != 0 || written != (size_t)bound->size) {
		printf("SASI_HDDSave: write error on %s (%zu of %ld bytes)\n",
		       bound->path, written, bound->size);
		s_Sasi_dirty_flag[slot] = 1;
		return SASI_HDD_SAVE_FAILED;
	}
	bound->saved_since_bind = 1;
	printf("SASI_HDDSave: saved %ld bytes to %s\n", bound->size, bound->path);
	return SASI_HDD_SAVE_OK;
}

int SASI_HDDOwningSlot(int exclude_slot, const char* path)
{
	int owner;
	pthread_mutex_lock(&s_hdd_save_lock);
	owner = SASI_HDDOwningSlotLocked(exclude_slot, path, 0, 0, 0);
	pthread_mutex_unlock(&s_hdd_save_lock);
	return owner;
}

static void SASI_RecordBindingIdentity(HddBinding* bound, const char* path,
                                       int has_identity, dev_t dev, ino_t ino)
{
	struct stat st;
	if (has_identity) {
		bound->has_identity = 1;
		bound->dev = dev;
		bound->ino = ino;
	} else if (path != NULL && stat(path, &st) == 0) {
		bound->has_identity = 1;
		bound->dev = st.st_dev;
		bound->ino = st.st_ino;
	} else {
		bound->has_identity = 0;
		bound->dev = 0;
		bound->ino = 0;
	}
}

// The image in slot's buffer was read from path: bind them.
// Returns 1 on success, or 0 if slot is invalid or another slot already owns
// the same backing file (checked by file identity).
int SASI_HDDBind(int slot, const char* path)
{
	int index = HDD_BUFFER_INDEX(slot);
	if (slot < 0 || slot >= HDD_IMAGE_SLOTS) {
		return 0;
	}
	pthread_mutex_lock(&s_hdd_save_lock);
	if (path != NULL && path[0] != '\0' && s_disk_image_buffer[index] != NULL && s_disk_image_buffer_size[index] > 0) {
		int owner = SASI_HDDOwningSlotLocked(slot, path, 0, 0, 0);
		if (owner >= 0) {
			printf("SASI_HDDBind: refusing duplicate mount of %s in slot %d (already owned by slot %d)\n",
			       path, slot, owner);
			pthread_mutex_unlock(&s_hdd_save_lock);
			return 0;
		}
		// A buffer bound for the first time was just read from the file, so
		// it matches it (anything written while it was being read is not
		// part of either image). Binding the same buffer again keeps its
		// pending writes.
		int same_binding = (s_hdd_bound[slot].buffer == s_disk_image_buffer[index] &&
		                    strcmp(s_hdd_bound[slot].path, path) == 0);
		if (s_hdd_bound[slot].buffer != s_disk_image_buffer[index]) {
			s_Sasi_dirty_flag[slot] = 0;
			s_hdd_bound[slot].saved_since_bind = 0;
		}
		strncpy(s_hdd_bound[slot].path, path, MAX_PATH - 1);
		s_hdd_bound[slot].path[MAX_PATH - 1] = '\0';
		s_hdd_bound[slot].buffer = s_disk_image_buffer[index];
		s_hdd_bound[slot].size = s_disk_image_buffer_size[index];
		if (!(same_binding && s_hdd_bound[slot].has_identity)) {
			SASI_RecordBindingIdentity(&s_hdd_bound[slot], path, 0, 0, 0);
		}
		s_hdd_generation[slot]++;
		pthread_mutex_unlock(&s_hdd_save_lock);
		return 1;
	} else {
		SASI_HDDClearBinding(slot);
		pthread_mutex_unlock(&s_hdd_save_lock);
		return (path == NULL || path[0] == '\0') ? 1 : 0;
	}
}

// The image was ejected: later writes to the buffer belong to no file.
void SASI_HDDUnbind(int slot)
{
	if (slot < 0 || slot >= HDD_IMAGE_SLOTS) {
		return;
	}
	pthread_mutex_lock(&s_hdd_save_lock);
	SASI_HDDClearBinding(slot);
	pthread_mutex_unlock(&s_hdd_save_lock);
}

unsigned int SASI_HDDGeneration(int slot)
{
	unsigned int gen;
	if (slot < 0 || slot >= HDD_IMAGE_SLOTS) {
		return 0;
	}
	pthread_mutex_lock(&s_hdd_save_lock);
	gen = s_hdd_generation[slot];
	pthread_mutex_unlock(&s_hdd_save_lock);
	return gen;
}

int SASI_HDDSave(int slot)
{
	int result;
	if (slot < 0 || slot >= HDD_IMAGE_SLOTS) {
		return SASI_HDD_SAVE_UNBOUND;
	}
	pthread_mutex_lock(&s_hdd_save_lock);
	result = SASI_HDDSaveLocked(slot);
	pthread_mutex_unlock(&s_hdd_save_lock);
	return result;
}

// Saves every slot with pending writes. FAILED if any dirty slot failed or had
// no binding, else OK if any slot was written, else CLEAN.
int SASI_HDDSaveAll(void)
{
	int result = SASI_HDD_SAVE_CLEAN;
	for (int slot = 0; slot < HDD_IMAGE_SLOTS; slot++) {
		int slotResult = SASI_HDDSave(slot);
		if (slotResult == SASI_HDD_SAVE_FAILED || slotResult == SASI_HDD_SAVE_UNBOUND) {
			result = SASI_HDD_SAVE_FAILED;
		} else if (slotResult == SASI_HDD_SAVE_OK && result == SASI_HDD_SAVE_CLEAN) {
			result = SASI_HDD_SAVE_OK;
		}
	}
	return result;
}

BYTE* SASI_HDDAllocStagingBuffer(long size)
{
	if (size <= 0) {
		return NULL;
	}
	return (BYTE*)malloc((size_t)size);
}

void SASI_HDDFreeStagingBuffer(BYTE* buffer)
{
	if (buffer != NULL) {
		free(buffer);
	}
}

// Atomically validates ownership, saves any pending writes in slot, installs
// staged_buffer as slot's live image, and binds it to path (with file identity).
// Returns 1 on success (taking ownership of staged_buffer). Returns 0 on
// refusal/failure without modifying slot's live buffer, binding, or dirty flag
// (caller retains ownership of staged_buffer and must free it).
int SASI_HDDCommitImage(int slot, BYTE* staged_buffer, long size, const char* path,
                        int has_identity, unsigned long long dev, unsigned long long ino)
{
	int index = HDD_BUFFER_INDEX(slot);
	int owner;
	int saveRes;
	if (slot < 0 || slot >= HDD_IMAGE_SLOTS || staged_buffer == NULL || size <= 0 || path == NULL || path[0] == '\0') {
		return 0;
	}
	pthread_mutex_lock(&s_hdd_save_lock);
	owner = SASI_HDDOwningSlotLocked(slot, path, has_identity, (dev_t)dev, (ino_t)ino);
	if (owner >= 0) {
		printf("SASI_HDDCommitImage: refusing duplicate mount of %s in slot %d (already owned by slot %d)\n",
		       path, slot, owner);
		pthread_mutex_unlock(&s_hdd_save_lock);
		return 0;
	}
	saveRes = SASI_HDDSaveLocked(slot);
	if (saveRes == SASI_HDD_SAVE_FAILED ||
	    (saveRes == SASI_HDD_SAVE_UNBOUND && slot < SASI_HDD_SLOTS && Config.HDImage[slot][0] != '\0')) {
		printf("SASI_HDDCommitImage: unsaved HDD writes in slot %d could not be saved - commit refused\n", slot);
		pthread_mutex_unlock(&s_hdd_save_lock);
		return 0;
	}
	// If the caller reopened the exact same backing file (matching the
	// binding's recorded device/inode) into the same slot while the live
	// mount is authoritative (writes were just flushed above, or already
	// flushed by an intervening save such as app deactivation), staged_buffer
	// may hold stale bytes read before those writes/saves. Keep the
	// authoritative live buffer and free staged_buffer. If the path was
	// externally replaced with a different inode while clean, install staging.
	if ((saveRes == SASI_HDD_SAVE_OK || s_hdd_bound[slot].saved_since_bind) &&
	    s_disk_image_buffer[index] != NULL &&
	    s_disk_image_buffer_size[index] == size &&
	    SASI_RecordedIdentityMatches(&s_hdd_bound[slot], has_identity, (dev_t)dev, (ino_t)ino, path)) {
		free(staged_buffer);
		strncpy(s_hdd_bound[slot].path, path, MAX_PATH - 1);
		s_hdd_bound[slot].path[MAX_PATH - 1] = '\0';
		SASI_RecordBindingIdentity(&s_hdd_bound[slot], path, has_identity, (dev_t)dev, (ino_t)ino);
		s_hdd_generation[slot]++;
		pthread_mutex_unlock(&s_hdd_save_lock);
		return 1;
	}
	if (s_disk_image_buffer[index] != NULL) {
		free(s_disk_image_buffer[index]);
	}
	s_disk_image_buffer[index] = staged_buffer;
	s_disk_image_buffer_size[index] = size;
	s_Sasi_dirty_flag[slot] = 0;
	strncpy(s_hdd_bound[slot].path, path, MAX_PATH - 1);
	s_hdd_bound[slot].path[MAX_PATH - 1] = '\0';
	s_hdd_bound[slot].buffer = staged_buffer;
	s_hdd_bound[slot].size = size;
	s_hdd_bound[slot].saved_since_bind = 0;
	SASI_RecordBindingIdentity(&s_hdd_bound[slot], path, has_identity, (dev_t)dev, (ino_t)ino);
	s_hdd_generation[slot]++;
	pthread_mutex_unlock(&s_hdd_save_lock);
	return 1;
}

// Replaces slot's HDD buffer with a new one of size bytes (contents
// undefined, for the caller to read the next image into). Unsaved writes to
// the old image are saved first; the new buffer is bound to nothing until the
// caller mounts it (SASI_HDDBind via X68000_LoadHDD).
// Returns NULL, leaving the old buffer, its binding and its pending writes
// as they were, when those writes could not be saved: the load is refused
// rather than the writes thrown away. (Ejecting the image unbinds it and
// gives up its unsaved writes; a load after that goes ahead.)
BYTE* SASI_HDDReplaceBuffer(int slot, long size)
{
	BYTE* buffer;
	int index = HDD_BUFFER_INDEX(slot);
	if (slot < 0 || slot >= HDD_IMAGE_SLOTS) {
		return NULL;
	}
	pthread_mutex_lock(&s_hdd_save_lock);
	if (SASI_HDDSaveLocked(slot) == SASI_HDD_SAVE_FAILED) {
		printf("SASI_HDDReplaceBuffer: unsaved HDD writes in slot %d could not be saved - load refused\n", slot);
		pthread_mutex_unlock(&s_hdd_save_lock);
		return NULL;
	}
	SASI_HDDClearBinding(slot);
	s_Sasi_dirty_flag[slot] = 0;
	if (s_disk_image_buffer[index] != NULL) {
		free(s_disk_image_buffer[index]);
		s_disk_image_buffer[index] = NULL;
		s_disk_image_buffer_size[index] = 0;
	}
	buffer = (BYTE*)malloc(size);
	s_disk_image_buffer[index] = buffer;
	s_disk_image_buffer_size[index] = buffer ? size : 0;
	pthread_mutex_unlock(&s_hdd_save_lock);
	return buffer;
}

// -----------------------------------------------------------------------
//   わりこみ～
// -----------------------------------------------------------------------
DWORD FASTCALL SASI_Int(BYTE irq)
{
	IRQH_IRQCallBack(irq);
if (hddtrace) {
FILE *fp;
fp=fopen("_trace68.txt", "a");
fprintf(fp, "Int (IRQ:%d)\n", irq);
fclose(fp);
}
	if (irq==1)
		return ((DWORD)IOC_IntVect+2);
	else
		return -1;
}


// -----------------------------------------------------------------------
//   初期化
// -----------------------------------------------------------------------
void SASI_Init(void)
{
	s_sasi_detected = 0;  /* Reset detection flag */
	s_scsi_boot_intercept_state = SASI_SCSI_INTERCEPT_DISARMED;
	SASI_Phase = 0;
	SASI_Sector = 0;
	SASI_Blocks = 0;
	SASI_CmdPtr = 0;
	SASI_Device = 0;
	SASI_Unit = 0;
	SASI_BufPtr = 0;
	SASI_BufSize = 256;
	SASI_RW = 0;
	SASI_Stat = 0;
	SASI_Error = 0;
	SASI_SenseStatPtr = 0;
	s_Sasi_slot = 0;
	// The dirty flags are left alone: they say whether a buffer differs from
	// its image file, which a machine reset does not change (writes made before
	// the reset still have to be saved).
}


// -----------------------------------------------------------------------
//   し−く（リード時）
// -----------------------------------------------------------------------
short SASI_Seek(void)
{
	// Read from memory buffer instead of file (sandbox-safe)
	DWORD offset = SASI_Sector << 8;  // sector * 256
	int index = HDD_BUFFER_INDEX(s_Sasi_slot);

if (hddtrace) {
FILE *fp_trace;
fp_trace=fopen("_trace68.txt", "a");
fprintf(fp_trace, "Seek  - Sector:%d  (Time:%08X)\n", SASI_Sector, timeGetTime());
fclose(fp_trace);
}
	ZeroMemory(SASI_Buf, 256);

	if (!SASI_IsSlotReady(s_Sasi_slot) || s_hdd_generation[s_Sasi_slot] != s_Sasi_cmd_generation) {
		return -1;  // Slot not ready or media changed mid-command
	}

	// Check if HDD buffer is valid
	if (s_disk_image_buffer[index] == NULL) {
		return -1;  // No HDD loaded
	}

	// Check if we have valid size info
	if (s_disk_image_buffer_size[index] <= 0) {
		return -1;  // No size info
	}

	// Check bounds
	if (offset + 256 > (DWORD)s_disk_image_buffer_size[index]) {
		return 0;  // Beyond image size
	}

	// Read from memory buffer
	memcpy(SASI_Buf, s_disk_image_buffer[index] + offset, 256);
	return 1;
}


// -----------------------------------------------------------------------
//   しーく（ライト時）
// -----------------------------------------------------------------------
short SASI_Flush(void)
{
	// Write to memory buffer (sandbox-safe)
	// Swift side saves the buffer to file when needed
	DWORD offset = SASI_Sector << 8;  // sector * 256
	int index = HDD_BUFFER_INDEX(s_Sasi_slot);

	if (!SASI_IsSlotReady(s_Sasi_slot) || s_hdd_generation[s_Sasi_slot] != s_Sasi_cmd_generation) {
		return -1;  // Slot not ready or media changed mid-command
	}

	// Check if HDD buffer is valid
	if (s_disk_image_buffer[index] == NULL) {
		return -1;  // No HDD loaded
	}

	// Check if we have valid size info
	if (s_disk_image_buffer_size[index] <= 0) {
		return -1;  // No size info
	}

	// Check bounds
	if (offset + 256 > (DWORD)s_disk_image_buffer_size[index]) {
		return 0;  // Beyond image size
	}

	// Write to memory buffer
	memcpy(s_disk_image_buffer[index] + offset, SASI_Buf, 256);

	// Mark as dirty for Swift-side saving
	s_Sasi_dirty_flag[s_Sasi_slot] = 1;

if (hddtrace) {
FILE *fp;
fp=fopen("_trace68.txt", "a");
fprintf(fp, "Sec Write  - Sector:%d  (Time:%08X)\n", SASI_Sector, timeGetTime());
fclose(fp);
}
	return 1;
}


// -----------------------------------------------------------------------
//   I/O Read
// -----------------------------------------------------------------------
BYTE FASTCALL SASI_Read(DWORD adr)
{
	BYTE ret = 0;
	short result;

	if (adr==0xe96003)
	{
		/* Phase=0 idle: all status bits clear (bus idle). */
		if (SASI_Phase)
			ret |= 2;		// Busy
		if (SASI_Phase>1)
			ret |= 1;		// Req
		if (SASI_Phase==2)
			ret |= 8;		// C/D
		if ((SASI_Phase==3)&&(SASI_RW))	// SASI_RW=1:Read
			ret |= 4;		// I/O
		if (SASI_Phase==9)		// Phase=9:SenseStatus中
			ret |= 4;		// I/O
		if ((SASI_Phase==4)||(SASI_Phase==5))
			ret |= 0x0c;		// I/O & C/D
		if (SASI_Phase==5)
			ret |= 0x10;		// MSG
	}
	else if (adr ==0xe96001)
	{
		if ((SASI_Phase==3)&&(SASI_RW))	// データリード中～
		{
			if ((SASI_BufPtr >= 0) && (SASI_BufPtr < (short)sizeof(SASI_Buf)) && (SASI_BufPtr < (short)SASI_BufSize))
				ret = SASI_Buf[SASI_BufPtr++];
			if (SASI_BufPtr>=SASI_BufSize)
			{
				SASI_Blocks--;
				if (SASI_Blocks)		// まだ読むブロックがある？
				{
					SASI_Sector++;
					SASI_BufPtr = 0;
					SASI_BufSize = 256;  // Reset to normal sector size for subsequent reads
					result = SASI_Seek();	// 次のセクタをバッファに読む
					if (result <= 0)		// result<=0：無効セクタまたは未準備スロット
					{
						SASI_Error = 0x0f;
						SASI_Phase++;
					}
				}
				else
					SASI_Phase++;		// 指定ブロックのリード完了
			}
		}
		else if (SASI_Phase==4)				// Status Phase
		{
			if (SASI_Error)
				ret = 0x02;
			else
				ret = SASI_Stat;
			SASI_Phase++;
		}
		else if (SASI_Phase==5)				// MessagePhase
		{
			SASI_Phase = 0;				// 0を返すだけ～。BusFreeに帰ります
		}
		else if (SASI_Phase==9)				// DataPhase(SenseStat専用)
		{
			if (SASI_SenseStatPtr < (BYTE)sizeof(SASI_SenseStatBuf))
				ret = SASI_SenseStatBuf[SASI_SenseStatPtr++];
			if (SASI_SenseStatPtr>=4)
			{
				SASI_Error = 0;
				SASI_Phase = 4;				// StatusPhaseへ
			}
		}
		if (SASI_Phase==4)
		{
			IOC_IntStat|=0x10;
			if (IOC_IntStat&8) IRQH_Int(1, &SASI_Int);
		}
	}

	if (hddtrace&&((SASI_Phase!=3)||(adr!=0xe96001)))
	{
		FILE *fp;
		fp=fopen("_trace68.txt", "a");
		//fprintf(fp, "Read  - Adr:%08X  Ret:%02X  Phase:%d BufPtr:%d  (Time:%08X)  @ $%08X\n", adr, ret, SASI_Phase, SASI_BufPtr, timeGetTime(), C68k_Get_Reg(&C68K, C68K_PC));

#if defined (HAVE_CYCLONE)	
		fprintf(fp, "Read  - Adr:%08X  Ret:%02X  Phase:%d BufPtr:%d  (Time:%08X)  @ $%08X\n", adr, ret, SASI_Phase, SASI_BufPtr, timeGetTime(), m68000_get_reg(M68K_PC));
#elif defined(HAVE_C68K) || defined(HAVE_MUSASHI)
		fprintf(fp, "Read  - Adr:%08X  Ret:%02X  Phase:%d BufPtr:%d  (Time:%08X)  @ $%08X\n", adr, ret, SASI_Phase, SASI_BufPtr, timeGetTime(), m68000_get_reg(M68K_PC));
#endif /* HAVE_C68K */
		fclose(fp);
	}

	StatBar_HDD((SASI_Phase)?2:0);

	/* Log SASI reads with PC and return value (gated — see s_sasi_access_trace) */
	if (s_sasi_access_trace) {
		extern void SCSI_LogText(const char *text);
		DWORD pc = 0;
#if defined(HAVE_C68K) || defined(HAVE_MUSASHI)
		pc = m68000_get_reg(M68K_PC) & 0x00ffffff;
#endif
		char sl[128];
		snprintf(sl, sizeof(sl), "SASI_R adr=$%06X ret=$%02X Phase=%d pc=$%06X",
			(unsigned)adr, (unsigned)ret, SASI_Phase, (unsigned)pc);
		SCSI_LogText(sl);
	}

	return ret;
}


// コマンドのチェック。正直、InsideX68k内の記述ではちと足りない ^^;。
// 未記述のものとして、
//   - C2h（初期化系？）。Unit以外のパラメータは無し。DataPhaseで10個のデータを書きこむ。
//   - 06h（フォーマット？）。論理ブロック指定あり（21hおきに指定している）。ブロック数のとこは6が指定されている。
void SASI_CheckCmd(void)
{
	short result;
	SASI_Unit = (SASI_Cmd[1]>>5)&1;			// X68kでは、ユニット番号は0か1しか取れない

	if (SASI_Device >= 8) {
		SASI_Stat = 0x02;
		SASI_Error = 0x7f;
		SASI_Phase += 2;
		return;
	}
	s_Sasi_slot = SASI_ResolveSlot(SASI_Device, SASI_Unit);
	s_Sasi_cmd_generation = (s_Sasi_slot >= 0 && s_Sasi_slot < SASI_HDD_SLOTS)
	                        ? s_hdd_generation[s_Sasi_slot] : 0;

	switch(SASI_Cmd[0])
	{
	case 0x00:					// Test Drive Ready
		if (SASI_IsSlotReady(s_Sasi_slot))
			SASI_Stat = 0;
		else
		{
			SASI_Stat = 0x02;
			SASI_Error = 0x7f;
		}
		SASI_Phase += 2;
		break;
	case 0x01:					// Recalibrate
		if (SASI_IsSlotReady(s_Sasi_slot))
		{
			SASI_Sector = 0;
			SASI_Stat = 0;
		}
		else
		{
			SASI_Stat = 0x02;
			SASI_Error = 0x7f;
		}
		SASI_Phase += 2;
		break;
	case 0x03:					// Request Sense Status
		SASI_SenseStatBuf[0] = SASI_Error;
		SASI_SenseStatBuf[1] = (BYTE)((SASI_Unit<<5)|((SASI_Sector>>16)&0x1f));
		SASI_SenseStatBuf[2] = (BYTE)(SASI_Sector>>8);
		SASI_SenseStatBuf[3] = (BYTE)SASI_Sector;
		SASI_Error = 0;
		SASI_Phase=9;
		SASI_Stat = 0;
		SASI_SenseStatPtr = 0;
		break;
	case 0x04:					// Format Drive
		SASI_Phase += 2;
		SASI_Stat = 0;
		break;
	case 0x08:					// Read Data
		SASI_Sector = (((DWORD)SASI_Cmd[1]&0x1f)<<16)|(((DWORD)SASI_Cmd[2])<<8)|((DWORD)SASI_Cmd[3]);
		SASI_Blocks = (DWORD)SASI_Cmd[4];
		SASI_Phase++;
		SASI_RW = 1;
		SASI_BufPtr = 0;
		SASI_BufSize = 256;  // Normal 256-byte sectors
		SASI_Stat = 0;
		result = SASI_Seek();
		if ( (result==0)||(result==-1) )
		{
			SASI_Phase++;
			SASI_Error = 0x0f;
		}
		break;
	case 0x0a:					// Write Data
		SASI_Sector = (((DWORD)SASI_Cmd[1]&0x1f)<<16)|(((DWORD)SASI_Cmd[2])<<8)|((DWORD)SASI_Cmd[3]);
		SASI_Blocks = (DWORD)SASI_Cmd[4];
		SASI_Phase++;
		SASI_RW = 0;
		SASI_BufPtr = 0;
		SASI_BufSize = 256;  // Normal 256-byte sectors
		SASI_Stat = 0;
		ZeroMemory(SASI_Buf, 256);
		result = SASI_Seek();
		if ( (result==0)||(result==-1) )
		{
			SASI_Phase++;
			SASI_Error = 0x0f;
		}
		break;
	case 0x0b:					// Seek
		if (SASI_IsSlotReady(s_Sasi_slot))
		{
			SASI_Stat = 0;
		}
		else
		{
			SASI_Stat = 0x02;
			SASI_Error = 0x7f;
		}
		SASI_Phase += 2;
//		SASI_Phase = 9;
		break;
	case 0x25:					// Read Capacity (SCSI command for HDD capacity)
		if (SASI_IsSlotReady(s_Sasi_slot))
		{
			DWORD sectorCount = SASI_GetSectorCount(s_Sasi_slot);
			if (sectorCount > 0) {
				// Return capacity data: Last logical block address (4 bytes) + Block length (4 bytes)
				DWORD lastLBA = sectorCount - 1;
				SASI_Buf[0] = (BYTE)(lastLBA >> 24);
				SASI_Buf[1] = (BYTE)(lastLBA >> 16);
				SASI_Buf[2] = (BYTE)(lastLBA >> 8);
				SASI_Buf[3] = (BYTE)lastLBA;
				SASI_Buf[4] = 0x00;  // Block length = 256 bytes
				SASI_Buf[5] = 0x00;
				SASI_Buf[6] = 0x01;
				SASI_Buf[7] = 0x00;
				
				SASI_BufPtr = 0;
				SASI_Phase = 3;  // Data phase
				SASI_RW = 1;     // Read operation
				SASI_Blocks = 1; // 1 block to read
				SASI_BufSize = 8; // 8 bytes for READ CAPACITY
				SASI_Stat = 0;
				printf("SASI: READ CAPACITY - sectors: %d, last LBA: %d\n", sectorCount, lastLBA);
			} else {
				SASI_Stat = 0x02;
				SASI_Error = 0x7f;
				SASI_Phase += 2;
			}
		}
		else
		{
			SASI_Stat = 0x02;
			SASI_Error = 0x7f;
			SASI_Phase += 2;
		}
		break;
	case 0xc2:
		SASI_Phase = 10;
		SASI_SenseStatPtr = 0;
		if (SASI_IsSlotReady(s_Sasi_slot))
			SASI_Stat = 0;
		else
		{
			SASI_Stat = 0x02;
			SASI_Error = 0x7f;
		}
		break;
	default:
		SASI_Phase += 2;
	}
if (hddtrace) {
FILE *fp;
fp=fopen("_trace68.txt", "a");
fprintf(fp, "Com.  - %02X  Dev:%d Unit:%d\n", SASI_Cmd[0], SASI_Device, SASI_Unit);
fclose(fp);
}
}


// -----------------------------------------------------------------------
//   I/O Write
// -----------------------------------------------------------------------
void FASTCALL SASI_Write(DWORD adr, BYTE data)
{
	short result;
	int i;
	BYTE bit;

	if (s_sasi_access_trace) {
		extern void SCSI_LogText(const char *text);
		DWORD wpc = 0;
#if defined(HAVE_C68K) || defined(HAVE_MUSASHI)
		wpc = m68000_get_reg(M68K_PC) & 0x00ffffff;
#endif
		char sl[128];
		snprintf(sl, sizeof(sl), "SASI_W adr=$%06X data=$%02X Phase=%d pc=$%06X",
		         (unsigned)adr, (unsigned)data, SASI_Phase, (unsigned)wpc);
		SCSI_LogText(sl);
	}

	if (hddtrace&&((SASI_Phase!=3)||(adr!=0xe96001)))
	{
		FILE *fp;
		fp=fopen("_trace68.txt", "a");
		//fprintf(fp, "Write - Adr:%08X Data:%02X  Phase:%d  (Time:%08X)  @ $%08X\n", adr, data, SASI_Phase, timeGetTime(), C68k_Get_Reg(&C68K, C68K_PC));

#if defined (HAVE_CYCLONE)
		fprintf(fp, "Write - Adr:%08X Data:%02X  Phase:%d  (Time:%08X)  @ $%08X\n", adr, data, SASI_Phase, timeGetTime(), m68000_get_reg(M68K_PC));
#elif defined(HAVE_C68K) || defined(HAVE_MUSASHI)
		fprintf(fp, "Write - Adr:%08X Data:%02X  Phase:%d  (Time:%08X)  @ $%08X\n", adr, data, SASI_Phase, timeGetTime(), m68000_get_reg(M68K_PC));
#endif
		fclose(fp);
	}
	if ( (adr==0xe96007)&&(SASI_Phase==0) )
	{
		if (s_scsi_boot_intercept_state == SASI_SCSI_INTERCEPT_ARMED) {
			// Reset with OPT.1 held asks for the standard device order,
			// floppy first. Injecting the SCSI boot here jumps to the HDD
			// before the IPL ROM ever decides the order, so defer the
			// intercept until after the IPL has tried FDD 0-3 (virtual
			// images and FLOPPY Ukun alike). If no bootable floppy is
			// found, the IPL falls through to SASI select and triggers
			// SCSI_InjectBoot() below.
			if (Keyboard_IsOPT1HeldThroughReset()) {
				extern void SCSI_LogText(const char *text);
				s_scsi_boot_intercept_state = SASI_SCSI_INTERCEPT_OPT1_WAIT_FDD;
				SCSI_LogText("SCSI_INJECT_BOOT: OPT.1 held - deferring until after IPL FDD boot check");
			} else {
				s_scsi_boot_intercept_state = SASI_SCSI_INTERCEPT_DISARMED;
				SCSI_InjectBoot();
				return;
			}
		} else if (s_scsi_boot_intercept_state == SASI_SCSI_INTERCEPT_OPT1_ARMED_POST_FDD) {
			extern void SCSI_LogText(const char *text);
			s_scsi_boot_intercept_state = SASI_SCSI_INTERCEPT_DISARMED;
			SCSI_LogText("SCSI_INJECT_BOOT: OPT.1 FDD boot fell through - injecting SCSI HDD boot");
			SCSI_InjectBoot();
			return;
		}
		SASI_Device = 0x7f;
		if (data)
		{
			for (i=0, bit=1; bit; i++, bit<<=1)
			{
				if (data&bit)
				{
					SASI_Device = i;
					break;
				}
			}
		}
		{
			int slot0 = SASI_ResolveSlot(SASI_Device, 0);
			int slot1 = SASI_ResolveSlot(SASI_Device, 1);
			int ready0 = SASI_IsSlotReady(slot0);
			int ready1 = SASI_IsSlotReady(slot1);
			extern void SCSI_LogText(const char *text);
			char slog[160];
			snprintf(slog, sizeof(slog),
			         "SASI_SEL dev=%d ready0=%d ready1=%d HDImg='%.40s' buf=%p size=%ld",
			         SASI_Device, ready0, ready1,
			         (slot0 >= 0) ? Config.HDImage[slot0] : "(inv)",
			         (slot0 >= 0) ? s_disk_image_buffer[HDD_BUFFER_INDEX(slot0)] : NULL,
			         (slot0 >= 0) ? s_disk_image_buffer_size[HDD_BUFFER_INDEX(slot0)] : 0L);
			SCSI_LogText(slog);
		}
		// On the SCSI buses every SASI ID mirrors the SCSI image (slot 0).  An
		// unformatted SCSI image must not answer selection, or the IPL ROM
		// would try to boot its all-zero first sector.
		if ( (SASI_Device < 8) &&
		     (SASI_IsSlotReady(SASI_ResolveSlot(SASI_Device, 0)) ||
		      SASI_IsSlotReady(SASI_ResolveSlot(SASI_Device, 1))) &&
		     !SCSI_IsBlankImageMounted() )
		{
			SASI_Phase++;
			SASI_CmdPtr = 0;
		}
		else
		{
			SASI_Phase = 0;
		}
	}
	else if ( (adr==0xe96003)&&(SASI_Phase==1) )
	{
		SASI_Phase++;
	}
	else if (adr==0xe96005)						// SASI Reset
	{
		s_sasi_detected = 1;  /* Controller detected, BSY→0 for protocol */
		SASI_Phase = 0;
		SASI_Sector = 0;
		SASI_Blocks = 0;
		SASI_CmdPtr = 0;
		SASI_Device = 0;
		SASI_Unit = 0;
		SASI_BufPtr = 0;
		SASI_BufSize = 256;
		SASI_RW = 0;
		SASI_Stat = 0;
		SASI_Error = 0;
		SASI_SenseStatPtr = 0;
	}
	else if (adr==0xe96001)
	{
		if (SASI_Phase==2)
		{
			if (SASI_CmdPtr < (BYTE)sizeof(SASI_Cmd))
				SASI_Cmd[SASI_CmdPtr++] = data;
			if (SASI_CmdPtr>=6)			// コマンド発行終了
			{
//				SASI_Phase++;
				SASI_CheckCmd();
			}
		}
		else if ((SASI_Phase==3)&&(!SASI_RW))		// データライト中～
		{
			if ((SASI_BufPtr >= 0) && (SASI_BufPtr < (short)sizeof(SASI_Buf)) && (SASI_BufPtr < (short)SASI_BufSize))
				SASI_Buf[SASI_BufPtr++] = data;
			if (SASI_BufPtr>=SASI_BufSize)
			{
				result = SASI_Flush();		// 現在のバッファを書き出す
				if (result <= 0)
				{
					SASI_Error = 0x0f;
					SASI_Phase++;
				}
				else
				{
					SASI_Blocks--;
					if (SASI_Blocks)		// まだ書くブロックがある？
					{
						SASI_Sector++;
						SASI_BufPtr = 0;
						SASI_BufSize = 256;  // Reset to normal sector size for subsequent writes
						result = SASI_Seek();	// 次のセクタをバッファに読む
						if (result <= 0)		// result<=0：無効セクタまたは未準備スロット
						{
							SASI_Error = 0x0f;
							SASI_Phase++;
						}
					}
					else
						SASI_Phase++;		// 指定ブロックのライト完了
				}
			}
		}
		else if (SASI_Phase==10)
		{
			SASI_SenseStatPtr++;
			if (SASI_SenseStatPtr==10)			// コマンド発行終了
			{
				SASI_Phase = 4;
			}
		}
		if (SASI_Phase==4)
		{
			IOC_IntStat|=0x10;
			if (IOC_IntStat&8) IRQH_Int(1, &SASI_Int);
		}
	}
	StatBar_HDD((SASI_Phase)?2:0);
}
