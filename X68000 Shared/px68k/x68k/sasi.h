#ifndef _winx68k_sasi
#define _winx68k_sasi

#include "common.h"

void SASI_Init(void);
BYTE FASTCALL SASI_Read(DWORD adr);
void FASTCALL SASI_Write(DWORD adr, BYTE data);
int SASI_IsReady(void);
void SASI_ArmSCSIBootIntercept(int arm);
void SASI_NotifyFDCAccess(void);
// Called with the CPU's PC between execution slices: a PC in main memory
// means a floppy booted, which ends the OPT.1 fall-through to the HDD.
void SASI_NotifyCPUAt(DWORD pc);
BYTE SASI_IsDirty(int slot);
void SASI_ClearDirtyFlag(int slot);
void SASI_SetDirtyFlag(int slot);

// SASI supports controller IDs 0-7 with units 0-1; slot = ID * 2 + unit
// (HD0-HD15). SCSI ID 0 of the SCSI image bus also uses slot 0; SCSI IDs 1-6
// get slots of their own after the SASI ones. The image of slot n lives in
// s_disk_image_buffer[4 + n], after the FDD buffers, so slot 0 stays at
// index 4.
#define SASI_HDD_SLOTS 16
#define SCSI_EXTRA_TARGETS 6
#define HDD_IMAGE_SLOTS (SASI_HDD_SLOTS + SCSI_EXTRA_TARGETS)
#define SCSI_TARGET_SLOT(id) ((id) == 0 ? 0 : SASI_HDD_SLOTS + (id) - 1)
#define HDD_BUFFER_INDEX(slot) (4 + (slot))
#define DISK_IMAGE_BUFFER_COUNT HDD_BUFFER_INDEX(HDD_IMAGE_SLOTS)
extern BYTE* s_disk_image_buffer[DISK_IMAGE_BUFFER_COUNT];
extern long s_disk_image_buffer_size[DISK_IMAGE_BUFFER_COUNT];

// HDD image write-back (a slot's buffer <-> its image file), for every image
// slot 0..HDD_IMAGE_SLOTS-1.
enum {
	SASI_HDD_SAVE_OK = 0,       // written to the bound file
	SASI_HDD_SAVE_CLEAN = 1,    // nothing written since the last save
	SASI_HDD_SAVE_UNBOUND = 2,  // the buffer belongs to no file (loading, ejected)
	SASI_HDD_SAVE_FAILED = 3    // could not write; the changes stay pending
};
int SASI_HDDOwningSlot(int exclude_slot, const char* path);
int SASI_HDDBind(int slot, const char* path);
void SASI_HDDUnbind(int slot);
unsigned int SASI_HDDGeneration(int slot);
int SASI_HDDSave(int slot);
int SASI_HDDSaveAll(void);
BYTE* SASI_HDDReplaceBuffer(int slot, long size);
BYTE* SASI_HDDAllocStagingBuffer(long size);
void SASI_HDDFreeStagingBuffer(BYTE* buffer);
int SASI_HDDCommitImage(int slot, BYTE* staged_buffer, long size, const char* path,
                        int has_identity, unsigned long long dev, unsigned long long ino);

extern char SASI_Name[16][MAX_PATH];

#endif //_winx68k_sasi
