// ---------------------------------------------------------------------------------------
//  WINDRV.H - Windrv / WindrvXM host folder device ($E9F000 / $E9F001)
//
//  The guest needs WindrvXM.SYS (co) in CONFIG.SYS; it hands Human68k's remote
//  drive requests ($40-$58) to these two ports. Drives are read-only
//  unless the host allows writing.
// ---------------------------------------------------------------------------------------

#ifndef _winx68k_windrv_h
#define _winx68k_windrv_h

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WINDRV_PORT0 0x00e9f000	// identification; Windrv: write runs the request at A5
#define WINDRV_PORT1 0x00e9f001	// WindrvXM: write $00 runs, read polls, write $FF releases

BYTE FASTCALL WINDRV_Read(DWORD adr);
void FASTCALL WINDRV_Write(DWORD adr, BYTE data);
void WINDRV_Reset(void);

// Host side. Call from the thread that runs the emulation. The guest sees a
// newly shared folder's drive after the next reset.
int  WINDRV_SetFolder(const char* path);
void WINDRV_ClearFolder(void);
int  WINDRV_IsActive(void);
// Every newly set folder starts out read-only. Takes effect at once.
void WINDRV_SetWritable(int writable);

#ifdef __cplusplus
}
#endif

#endif
