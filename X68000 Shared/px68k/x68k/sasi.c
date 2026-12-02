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

#undef File_Open
#undef File_Close
#undef File_Read
#undef File_Seek
#undef File_Write
#define File_Open	Sasi_Open
#define File_Close	Sasi_Close
#define File_Read	Sasi_Read
#define File_Seek	Sasi_Seek
#define File_Write	Sasi_Write
extern BYTE* s_disk_image_buffer[5];
extern long s_disk_image_buffer_size[5];

static int s_Sasi_pos;
static DWORD s_Sasi_image_size[5] = {0}; // Track HDD image sizes for capacity reporting
static BYTE s_Sasi_dirty_flag[5] = {0}; // Track if HDD data has been modified

static int SASI_IsDriveReady(int index)
{
	if (index < 0 || index >= 16) {
		return 0;
	}
	return (Config.HDImage[index][0] != '\0') ? 1 : 0;
}

FILEH Sasi_Open(const char* filename) {
//	printf( "%s( \"%s\" )\n", __FUNCTION__, filename );
	s_Sasi_pos = 0;
	return (FILEH)s_disk_image_buffer[4];
}

int Sasi_Read( HANDLE fp, void* buf, int size ) {
//	printf( "%s( %p, %p, %d )\n", __FUNCTION__, fp, buf, size );
	if (s_disk_image_buffer[4] == NULL || size <= 0) {
		ZeroMemory(buf, (size > 0) ? size : 0);
		return 0;
	}
	// Bounds check: s_Sasi_pos comes from guest-controlled seek offsets
	if (s_Sasi_pos < 0 || (long)s_Sasi_pos >= s_disk_image_buffer_size[4]) {
		ZeroMemory(buf, size);
		return 0;
	}
	if ((long)s_Sasi_pos + (long)size > s_disk_image_buffer_size[4]) {
		ZeroMemory(buf, size);
		size = (int)(s_disk_image_buffer_size[4] - (long)s_Sasi_pos);
	}
	BYTE* pos = s_disk_image_buffer[4];
	pos += s_Sasi_pos;
	memcpy( buf, pos, size );
	s_Sasi_pos += size;

	return size;
}
int Sasi_Write( HANDLE fp, void* buf, int size ) {
//	printf( "%s( %p, %p, %d )\n", __FUNCTION__, fp, buf, size );
	if (s_disk_image_buffer[4] == NULL || size <= 0) {
		return 0;
	}
	// Bounds check: s_Sasi_pos comes from guest-controlled seek offsets
	if (s_Sasi_pos < 0 || (long)s_Sasi_pos >= s_disk_image_buffer_size[4]) {
		return 0;
	}
	if ((long)s_Sasi_pos + (long)size > s_disk_image_buffer_size[4]) {
		size = (int)(s_disk_image_buffer_size[4] - (long)s_Sasi_pos);
	}
	BYTE* pos = s_disk_image_buffer[4];
	pos += s_Sasi_pos;
	memcpy( pos, buf, size );
	s_Sasi_pos += size;

	return size;
}

int Sasi_Seek( HANDLE fp, int pos, int type ) {
	switch(type) {
		case FSEEK_SET:
			s_Sasi_pos = (pos >= 0) ? pos : 0;
			break;
		default:
			printf("***Unknown Type***\n");
	}
	return pos;
}

int Sasi_Close( HANDLE fp ) {
	return 0;
}

// Set HDD image size for capacity reporting (called when loading HDD)
void SASI_SetImageSize(int drive, DWORD size_bytes) {
	if (drive >= 0 && drive < 5) {
		s_Sasi_image_size[drive] = size_bytes;
		// printf("SASI_SetImageSize: Set drive %d size to %d bytes (%d MB)\n", 
		       // drive, size_bytes, size_bytes / (1024*1024));
	} else {
		// printf("SASI_SetImageSize: Invalid drive index %d\n", drive);
	}
}

// Get number of sectors for specified drive
static DWORD SASI_GetSectorCount(int drive) {
	if (drive >= 0 && drive < 5 && s_Sasi_image_size[drive] > 0) {
		return s_Sasi_image_size[drive] / 256;  // 256 bytes per sector
	}
	return 0;
}

// Get HDD image size for specified drive (public function)
DWORD SASI_GetImageSize(int drive) {
	if (drive >= 0 && drive < 5) {
		DWORD size = s_Sasi_image_size[drive];
		printf("SASI_GetImageSize: Drive %d size is %d bytes\n", drive, size);
		return size;
	}
	printf("SASI_GetImageSize: Invalid drive index %d\n", drive);
	return 0;
}

// Check if HDD has been modified since last save
BYTE SASI_IsDirty(int drive) {
	if (drive >= 0 && drive < 5) {
		return s_Sasi_dirty_flag[drive];
	}
	return 0;
}

// Clear dirty flag after successful save
void SASI_ClearDirtyFlag(int drive) {
	if (drive >= 0 && drive < 5) {
		s_Sasi_dirty_flag[drive] = 0;
	}
}

// Set dirty flag (called from SCSI IOCS write handler)
void SASI_SetDirtyFlag(int drive) {
	if (drive >= 0 && drive < 5) {
		s_Sasi_dirty_flag[drive] = 1;
	}
}

// -----------------------------------------------------------------------
//   HDD image write-back
//
//   The HDD image (SASI or SCSI) lives in s_disk_image_buffer[4]; guest
//   writes go to that buffer and are written back to the image file later.
//   The buffer is bound to the file it was read from when the image is
//   mounted, and the binding ends as soon as the buffer is replaced, so a
//   save never writes one image's data (or a half-read buffer) into another
//   image's file. A save only happens when the guest has written something.
// -----------------------------------------------------------------------
static pthread_mutex_t s_hdd_save_lock = PTHREAD_MUTEX_INITIALIZER;
static char  s_hdd_bound_path[MAX_PATH];
static BYTE* s_hdd_bound_buffer = NULL;
static long  s_hdd_bound_size = 0;

static int SASI_HDDSaveLocked(void)
{
	FILE* fp;
	long fileSize;
	size_t written;

	if (!s_Sasi_dirty_flag[0]) {
		return SASI_HDD_SAVE_CLEAN;
	}
	if (s_hdd_bound_path[0] == '\0' || s_hdd_bound_buffer == NULL ||
	    s_hdd_bound_buffer != s_disk_image_buffer[4] ||
	    s_hdd_bound_size != s_disk_image_buffer_size[4] || s_hdd_bound_size <= 0) {
		return SASI_HDD_SAVE_UNBOUND;
	}
	// Overwrite in place: never create or truncate the file. A file that
	// is gone or has changed size is not the image this buffer came from.
	fp = fopen(s_hdd_bound_path, "r+b");
	if (fp == NULL) {
		printf("SASI_HDDSave: cannot open %s for writing\n", s_hdd_bound_path);
		return SASI_HDD_SAVE_FAILED;
	}
	if (fseek(fp, 0, SEEK_END) != 0 || (fileSize = ftell(fp)) != s_hdd_bound_size) {
		printf("SASI_HDDSave: %s is not %ld bytes - not saved\n", s_hdd_bound_path, s_hdd_bound_size);
		fclose(fp);
		return SASI_HDD_SAVE_FAILED;
	}
	rewind(fp);
	// Clear the flag before copying: a guest write made during the copy
	// sets it again and is saved next time.
	s_Sasi_dirty_flag[0] = 0;
	written = fwrite(s_hdd_bound_buffer, 1, (size_t)s_hdd_bound_size, fp);
	if (fclose(fp) != 0 || written != (size_t)s_hdd_bound_size) {
		printf("SASI_HDDSave: write error on %s (%zu of %ld bytes)\n",
		       s_hdd_bound_path, written, s_hdd_bound_size);
		s_Sasi_dirty_flag[0] = 1;
		return SASI_HDD_SAVE_FAILED;
	}
	printf("SASI_HDDSave: saved %ld bytes to %s\n", s_hdd_bound_size, s_hdd_bound_path);
	return SASI_HDD_SAVE_OK;
}

// The image in s_disk_image_buffer[4] was read from path: bind them.
void SASI_HDDBind(const char* path)
{
	pthread_mutex_lock(&s_hdd_save_lock);
	if (path != NULL && s_disk_image_buffer[4] != NULL && s_disk_image_buffer_size[4] > 0) {
		// A buffer bound for the first time was just read from the file, so
		// it matches it (anything written while it was being read is not
		// part of either image). Binding the same buffer again keeps its
		// pending writes.
		if (s_hdd_bound_buffer != s_disk_image_buffer[4]) {
			s_Sasi_dirty_flag[0] = 0;
		}
		strncpy(s_hdd_bound_path, path, MAX_PATH - 1);
		s_hdd_bound_path[MAX_PATH - 1] = '\0';
		s_hdd_bound_buffer = s_disk_image_buffer[4];
		s_hdd_bound_size = s_disk_image_buffer_size[4];
	} else {
		s_hdd_bound_path[0] = '\0';
		s_hdd_bound_buffer = NULL;
		s_hdd_bound_size = 0;
	}
	pthread_mutex_unlock(&s_hdd_save_lock);
}

// The image was ejected: later writes to the buffer belong to no file.
void SASI_HDDUnbind(void)
{
	pthread_mutex_lock(&s_hdd_save_lock);
	s_hdd_bound_path[0] = '\0';
	s_hdd_bound_buffer = NULL;
	s_hdd_bound_size = 0;
	pthread_mutex_unlock(&s_hdd_save_lock);
}

int SASI_HDDSave(void)
{
	int result;
	pthread_mutex_lock(&s_hdd_save_lock);
	result = SASI_HDDSaveLocked();
	pthread_mutex_unlock(&s_hdd_save_lock);
	return result;
}

// Replaces the HDD buffer with a new one of size bytes (contents undefined,
// for the caller to read the next image into). Unsaved writes to the old
// image are saved first; the new buffer is bound to nothing until the
// caller mounts it (SASI_HDDBind via X68000_LoadHDD).
// Returns NULL, leaving the old buffer, its binding and its pending writes
// as they were, when those writes could not be saved: the load is refused
// rather than the writes thrown away. (Ejecting the image unbinds it and
// gives up its unsaved writes; a load after that goes ahead.)
BYTE* SASI_HDDReplaceBuffer(long size)
{
	BYTE* buffer;
	pthread_mutex_lock(&s_hdd_save_lock);
	if (SASI_HDDSaveLocked() == SASI_HDD_SAVE_FAILED) {
		printf("SASI_HDDReplaceBuffer: unsaved HDD writes could not be saved - load refused\n");
		pthread_mutex_unlock(&s_hdd_save_lock);
		return NULL;
	}
	s_hdd_bound_path[0] = '\0';
	s_hdd_bound_buffer = NULL;
	s_hdd_bound_size = 0;
	s_Sasi_dirty_flag[0] = 0;
	if (s_disk_image_buffer[4] != NULL) {
		free(s_disk_image_buffer[4]);
		s_disk_image_buffer[4] = NULL;
		s_disk_image_buffer_size[4] = 0;
	}
	buffer = (BYTE*)malloc(size);
	s_disk_image_buffer[4] = buffer;
	s_disk_image_buffer_size[4] = buffer ? size : 0;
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
	
	// Initialize image size array. The dirty flags are left alone: they say
	// whether the buffer differs from the image file, which a machine reset
	// does not change (writes made before the reset still have to be saved).
	for (int i = 0; i < 5; i++) {
		s_Sasi_image_size[i] = 0;
	}

	// Restore HDD size from memory buffer (set by Swift side)
	// This avoids file access which may fail in sandboxed environment
	if (s_disk_image_buffer[4] != NULL && s_disk_image_buffer_size[4] > 0) {
		DWORD size = (DWORD)s_disk_image_buffer_size[4];
		for (int i = 0; i < 5; i++) {
			s_Sasi_image_size[i] = size;
		}
		printf("SASI_Init: Restored HDD size from buffer: %ld bytes (%ld MB)\n",
		       s_disk_image_buffer_size[4], s_disk_image_buffer_size[4] / (1024*1024));
	}
}


// -----------------------------------------------------------------------
//   し−く（リード時）
// -----------------------------------------------------------------------
short SASI_Seek(void)
{
	// Read from memory buffer instead of file (sandbox-safe)
	DWORD offset = SASI_Sector << 8;  // sector * 256

if (hddtrace) {
FILE *fp_trace;
fp_trace=fopen("_trace68.txt", "a");
fprintf(fp_trace, "Seek  - Sector:%d  (Time:%08X)\n", SASI_Sector, timeGetTime());
fclose(fp_trace);
}
	ZeroMemory(SASI_Buf, 256);

	// Check if HDD buffer is valid
	if (s_disk_image_buffer[4] == NULL) {
		return -1;  // No HDD loaded
	}

	// Check if we have valid size info
	if (s_disk_image_buffer_size[4] <= 0) {
		return -1;  // No size info
	}

	// Check bounds
	if (offset + 256 > (DWORD)s_disk_image_buffer_size[4]) {
		return 0;  // Beyond image size
	}

	// Read from memory buffer
	memcpy(SASI_Buf, s_disk_image_buffer[4] + offset, 256);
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

	// Check if HDD buffer is valid
	if (s_disk_image_buffer[4] == NULL) {
		return -1;  // No HDD loaded
	}

	// Check if we have valid size info
	if (s_disk_image_buffer_size[4] <= 0) {
		return -1;  // No size info
	}

	// Check bounds
	if (offset + 256 > (DWORD)s_disk_image_buffer_size[4]) {
		return 0;  // Beyond image size
	}

	// Write to memory buffer
	memcpy(s_disk_image_buffer[4] + offset, SASI_Buf, 256);

	// Mark as dirty for Swift-side saving
	s_Sasi_dirty_flag[0] = 1;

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
					if (!result)		// result=0：イメージの最後（＝無効なセクタ）なら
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
#elif defined (HAVE_C68K)
		fprintf(fp, "Read  - Adr:%08X  Ret:%02X  Phase:%d BufPtr:%d  (Time:%08X)  @ $%08X\n", adr, ret, SASI_Phase, SASI_BufPtr, timeGetTime(), C68k_Get_PC(&C68K));
#endif /* HAVE_C68K */
		fclose(fp);
	}

	StatBar_HDD((SASI_Phase)?2:0);

	/* Log SASI reads with PC and return value (gated — see s_sasi_access_trace) */
	if (s_sasi_access_trace) {
		extern void SCSI_LogText(const char *text);
		DWORD pc = 0;
#if defined(HAVE_C68K)
		pc = C68k_Get_PC(&C68K) & 0x00ffffff;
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

	// Validate SASI_Device before accessing Config.HDImage[16] array
	if (SASI_Device >= 8) {
		SASI_Stat = 0x02;
		SASI_Error = 0x7f;
		SASI_Phase += 2;
		return;
	}

	switch(SASI_Cmd[0])
	{
	case 0x00:					// Test Drive Ready
		if (SASI_IsDriveReady(SASI_Device*2+SASI_Unit))
			SASI_Stat = 0;
		else
		{
			SASI_Stat = 0x02;
			SASI_Error = 0x7f;
		}
		SASI_Phase += 2;
		break;
	case 0x01:					// Recalibrate
		if (SASI_IsDriveReady(SASI_Device*2+SASI_Unit))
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
		if (SASI_IsDriveReady(SASI_Device*2+SASI_Unit))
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
		if (SASI_IsDriveReady(SASI_Device*2+SASI_Unit))
		{
			DWORD sectorCount = SASI_GetSectorCount(SASI_Device*2+SASI_Unit);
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
		if (SASI_IsDriveReady(SASI_Device*2+SASI_Unit))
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
#if defined(HAVE_C68K)
		wpc = C68k_Get_PC(&C68K) & 0x00ffffff;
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
#elif defined (HAVE_C68K)
		fprintf(fp, "Write - Adr:%08X Data:%02X  Phase:%d  (Time:%08X)  @ $%08X\n", adr, data, SASI_Phase, timeGetTime(), C68k_Get_PC(&C68K));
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
		printf("SASI_Write: device select data=$%02X HDImage[0]='%.20s' buf=%p size=%ld\n",
		       (unsigned int)data,
		       Config.HDImage[0],
		       s_disk_image_buffer[4],
		       s_disk_image_buffer_size[4]);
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
		// Check valid device range (0-7) before accessing Config.HDImage[16]
		{
			int ready0 = (SASI_Device < 8) ? SASI_IsDriveReady(SASI_Device*2) : 0;
			int ready1 = (SASI_Device < 8) ? SASI_IsDriveReady(SASI_Device*2+1) : 0;
			extern void SCSI_LogText(const char *text);
			char slog[160];
			snprintf(slog, sizeof(slog),
			         "SASI_SEL dev=%d ready0=%d ready1=%d HDImg='%.40s' buf=%p size=%ld",
			         SASI_Device, ready0, ready1,
			         (SASI_Device < 8) ? Config.HDImage[SASI_Device*2] : "(inv)",
			         s_disk_image_buffer[4],
			         s_disk_image_buffer_size[4]);
			SCSI_LogText(slog);
		}
		// X68000_SCSI_Mount mirrors the SCSI image into the SASI slots.  An
		// unformatted SCSI image must not answer selection, or the IPL ROM
		// would try to boot its all-zero first sector.
		if ( (SASI_Device < 8) &&
		     (SASI_IsDriveReady(SASI_Device*2) || SASI_IsDriveReady(SASI_Device*2+1)) &&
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
				SASI_Blocks--;
				if (SASI_Blocks)		// まだ書くブロックがある？
				{
					SASI_Sector++;
					SASI_BufPtr = 0;
					SASI_BufSize = 256;  // Reset to normal sector size for subsequent writes
					result = SASI_Seek();	// 次のセクタをバッファに読む
					if (!result)		// result=0：イメージの最後（＝無効なセクタ）なら
					{
						SASI_Error = 0x0f;
						SASI_Phase++;
					}
				}
				else
					SASI_Phase++;		// 指定ブロックのライト完了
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
