// ---------------------------------------------------------------------------------------
//  WINDRV_FS.H - host folder seen as a Human68k remote drive
//
//  Host side of windrv.c. Nothing here touches guest memory: windrv.c copies
//  the request in and the answer out.
// ---------------------------------------------------------------------------------------

#ifndef _winx68k_windrv_fs_h
#define _winx68k_windrv_fs_h

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Human68k DOS error codes
#define WFS_INVALIDFUNC  (-1)
#define WFS_FILENOTFND   (-2)
#define WFS_DIRNOTFND    (-3)
#define WFS_OVEROPENED   (-4)
#define WFS_CANTACCESS   (-5)
#define WFS_NOTOPENED    (-6)
#define WFS_OUTOFMEM     (-8)
#define WFS_ILLEGALMOD   (-12)
#define WFS_INVALIDPATH  (-13)
#define WFS_INVALIDPRM   (-14)
#define WFS_NOTIOCTRL    (-17)
#define WFS_LASTFILE     (-18)
#define WFS_CANTWRITE    (-19)
#define WFS_DIRALREADY   (-20)
#define WFS_CANTDELETE   (-21)
#define WFS_CANTRENAME   (-22)
#define WFS_DISKFULL     (-23)
#define WFS_CANTSEEK     (-25)
#define WFS_FILEEXIST    (-80)

// Reported through the request's error code instead of its result
#define WFS_FATAL_INVALIDUNIT    (-96)
#define WFS_FATAL_INVALIDCOMMAND (-95)
#define WFS_FATAL_WRITEPROTECT   (-94)
#define WFS_FATAL_MEDIAOFFLINE   (-93)

#define WFS_ATTR_READONLY  0x01
#define WFS_ATTR_VOLUME    0x08
#define WFS_ATTR_DIRECTORY 0x10
#define WFS_ATTR_ARCHIVE   0x20

// Longest Human68k name: 18 + '.' + 3, and the terminator
#define WFS_NAME_SIZE 23

// The name buffer of DOS _NAMESTS, without the drive number
typedef struct {
	uint8_t path[65];	// separators are $09, '\' or '/'
	uint8_t name[8];	// padded with $20
	uint8_t ext[3];		// padded with $20
	uint8_t add[10];	// padded with $00
} WindrvName;

typedef struct {
	uint8_t  attr;
	uint16_t time;
	uint16_t date;
	uint32_t size;
	uint8_t  name[WFS_NAME_SIZE];	// Shift-JIS
} WindrvEntry;

// Shares a folder in place of the current one. Returns 1 on success; on
// failure the current folder stays. Files the guest had open are closed.
// A newly shared folder is always read-only.
int  WindrvFs_SetRoot(const char* path);
void WindrvFs_ClearRoot(void);
int  WindrvFs_HasRoot(void);
// Until writing is allowed, everything that would change the folder answers
// WFS_FATAL_WRITEPROTECT.
void WindrvFs_SetWritable(int writable);
int  WindrvFs_IsWritable(void);
// Bytes available on the folder's volume.
uint64_t WindrvFs_FreeSpace(void);
// Closes the guest's files and searches (machine reset).
void WindrvFs_Reset(void);

int WindrvFs_CheckDir(const WindrvName* name);
int WindrvFs_GetAttr(const WindrvName* name);
// First: returns 0 and the search id for Next, or an error.
// Next: *index is the position the last call left; it is advanced.
int WindrvFs_FindFirst(const WindrvName* name, uint8_t attr, uint32_t* id, WindrvEntry* out);
int WindrvFs_FindNext(uint32_t id, uint16_t* index, WindrvEntry* out);
// Files are identified by the address of the guest's FCB.
int WindrvFs_Open(uint32_t key, const WindrvName* name, int forWriting, WindrvEntry* out);
// Creates a file and opens it for reading and writing. An existing file is
// emptied if overwrite is set, and an error otherwise.
int WindrvFs_Create(uint32_t key, const WindrvName* name, uint8_t attr, int overwrite, WindrvEntry* out);
int WindrvFs_Close(uint32_t key);
// Returns the number of bytes read, 0 at the end of the file.
int WindrvFs_Read(uint32_t key, uint32_t pos, uint8_t* buf, uint32_t size);
// Returns the number of bytes written; fewer than asked for if the disk is full.
int WindrvFs_Write(uint32_t key, uint32_t pos, const uint8_t* buf, uint32_t size);
int WindrvFs_Truncate(uint32_t key, uint32_t size);
int WindrvFs_SetTime(uint32_t key, uint16_t date, uint16_t time);
// File size, or an error.
int WindrvFs_Size(uint32_t key);

int WindrvFs_MakeDir(const WindrvName* name);
int WindrvFs_RemoveDir(const WindrvName* name);
int WindrvFs_Delete(const WindrvName* name);
int WindrvFs_Rename(const WindrvName* from, const WindrvName* to);
// Only the read-only attribute of files can be changed. Returns the attribute
// the entry then has.
int WindrvFs_SetAttr(const WindrvName* name, uint8_t attr);

// Host file name (UTF-8) to Human68k name (Shift-JIS). suffix < 0 for the
// plain name, otherwise '@' and the number in base 36 go before the extension.
// Returns 1 when the result says exactly what the host name says, 0 when
// something was replaced or cut, -1 when no name can be made.
int WindrvFs_ConvertName(const char* host, int suffix, uint8_t out[WFS_NAME_SIZE]);

#ifdef __cplusplus
}
#endif

#endif
