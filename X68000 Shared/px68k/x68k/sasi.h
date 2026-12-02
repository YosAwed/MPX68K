#ifndef _winx68k_sasi
#define _winx68k_sasi

#include "common.h"

void SASI_Init(void);
BYTE FASTCALL SASI_Read(DWORD adr);
void FASTCALL SASI_Write(DWORD adr, BYTE data);
int SASI_IsReady(void);
void SASI_SetImageSize(int drive, DWORD size_bytes);
DWORD SASI_GetImageSize(int drive);
void SASI_ArmSCSIBootIntercept(int arm);
void SASI_NotifyFDCAccess(void);
// Called with the CPU's PC between execution slices: a PC in main memory
// means a floppy booted, which ends the OPT.1 fall-through to the HDD.
void SASI_NotifyCPUAt(DWORD pc);
BYTE SASI_IsDirty(int drive);
void SASI_ClearDirtyFlag(int drive);
void SASI_SetDirtyFlag(int drive);

// HDD image write-back (s_disk_image_buffer[4] <-> image file).
enum {
	SASI_HDD_SAVE_OK = 0,       // written to the bound file
	SASI_HDD_SAVE_CLEAN = 1,    // nothing written since the last save
	SASI_HDD_SAVE_UNBOUND = 2,  // the buffer belongs to no file (loading, ejected)
	SASI_HDD_SAVE_FAILED = 3    // could not write; the changes stay pending
};
void SASI_HDDBind(const char* path);
void SASI_HDDUnbind(void);
int SASI_HDDSave(void);
BYTE* SASI_HDDReplaceBuffer(long size);

extern char SASI_Name[16][MAX_PATH];

#endif //_winx68k_sasi
