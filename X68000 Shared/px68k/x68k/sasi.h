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

extern char SASI_Name[16][MAX_PATH];

#endif //_winx68k_sasi
