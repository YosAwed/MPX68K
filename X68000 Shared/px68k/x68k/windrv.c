// ---------------------------------------------------------------------------------------
//  WINDRV.C - Windrv / WindrvXM host folder device ($E9F000 / $E9F001)
//
//  Written for MPX68K. The port protocol is that of WindrvXM.SYS 0.27 by co
//  (CC0); request layouts follow Human68k's remote device driver interface.
//  Drive parameters and the answers to IOCTRL and drive control follow
//  PiSCSI's cfilesystem.cpp (see ATTRIBUTION.md).
//
//  Requests are run to completion inside the write that starts them, so a
//  WindrvXM handle is always finished by the time it is polled.
// ---------------------------------------------------------------------------------------

#include "common.h"
#include "windrv.h"
#include "windrv_fs.h"
#include "x68kmemory.h"
#include "../m68000/m68000.h"

#include <pthread.h>
#include <string.h>

#define HANDLE_DONE 1
#define RAM_END     0x00c00000	// requests, names and FCBs live in main memory
#define BUFFER_END  0x00e80000	// file data may also go straight to video memory
#define ROM_START   0x00f00000	// ... and be written from ROM

#define SECTORS_PER_CLUSTER 64
#define BYTES_PER_SECTOR    512
#define MEDIA_REMOTE        0xf3

// ---- Guest memory ----

static DWORD get_long(DWORD a)
{
	return ((DWORD)Memory_ReadB(a) << 24) | ((DWORD)Memory_ReadB(a + 1) << 16) |
	       ((DWORD)Memory_ReadB(a + 2) << 8) | Memory_ReadB(a + 3);
}

static WORD get_word(DWORD a)
{
	return (WORD)((Memory_ReadB(a) << 8) | Memory_ReadB(a + 1));
}

static void put_word(DWORD a, WORD v)
{
	Memory_WriteB(a, (BYTE)(v >> 8));
	Memory_WriteB(a + 1, (BYTE)v);
}

static void put_long(DWORD a, DWORD v)
{
	put_word(a, (WORD)(v >> 16));
	put_word(a + 2, (WORD)v);
}

static void get_bytes(DWORD a, BYTE* p, int n)
{
	while (n-- > 0) *p++ = Memory_ReadB(a++);
}

static int in_ram(DWORD a, DWORD size)
{
	return a < RAM_END && size <= RAM_END - a;
}

// Pointer field of a request. The upper byte is not part of the address.
// Returns 0 (never a valid buffer) when the area is not in main memory.
static DWORD get_ptr(DWORD a, DWORD size)
{
	DWORD p = get_long(a) & 0x00ffffff;
	return in_ram(p, size) ? p : 0;
}

static int get_name(DWORD a, WindrvName* name)
{
	DWORD p = get_ptr(a, 88);

	if (!p) return 0;
	get_bytes(p + 2, name->path, sizeof(name->path));
	get_bytes(p + 67, name->name, sizeof(name->name));
	get_bytes(p + 75, name->ext, sizeof(name->ext));
	get_bytes(p + 78, name->add, sizeof(name->add));
	return 1;
}

// ---- Requests ----

static void put_files(DWORD p, DWORD id, WORD index, const WindrvEntry* e)
{
	int i;

	put_long(p + 2, id);
	put_word(p + 8, id ? index : 0xffff);	// -1: no further entries
	Memory_WriteB(p + 21, e->attr);
	put_word(p + 22, e->time);
	put_word(p + 24, e->date);
	put_long(p + 26, e->size);
	for (i = 0; i < WFS_NAME_SIZE; i++) Memory_WriteB(p + 30 + (DWORD)i, e->name[i]);
}

static int do_files(DWORD req)
{
	WindrvName name;
	WindrvEntry e;
	uint32_t id;
	DWORD p = get_ptr(req + 18, 53);
	int r;

	if (!p || !get_name(req + 14, &name)) return WFS_INVALIDPRM;
	put_word(p + 8, 0xffff);
	r = WindrvFs_FindFirst(&name, Memory_ReadB(p), &id, &e);
	if (r == 0) put_files(p, id, 0, &e);
	return r;
}

static int do_nfiles(DWORD req)
{
	WindrvEntry e;
	uint32_t id;
	uint16_t index;
	DWORD p = get_ptr(req + 18, 53);
	int r;

	if (!p) return WFS_INVALIDPRM;
	id = get_long(p + 2);
	index = get_word(p + 8);
	if (index == 0xffff) return WFS_LASTFILE;
	r = WindrvFs_FindNext(id, &index, &e);
	if (r == 0) put_files(p, id, index, &e);
	else put_word(p + 8, 0xffff);
	return r;
}

static void put_fcb(DWORD fcb, const WindrvEntry* e)
{
	Memory_WriteB(fcb + 47, e->attr);
	put_word(fcb + 58, e->time);
	put_word(fcb + 60, e->date);
	put_long(fcb + 64, e->size);
}

static int do_open(DWORD req)
{
	WindrvName name;
	WindrvEntry e;
	DWORD fcb = get_ptr(req + 22, 96);
	int r, writing = 0;

	if (!fcb || !get_name(req + 14, &name)) return WFS_INVALIDPRM;
	switch (Memory_ReadB(fcb + 14) & 0x0f) {	// access mode: a byte, seen on Human68k 3.02
	case 0: break;
	case 1: case 2: writing = 1; break;
	default: return WFS_ILLEGALMOD;
	}
	r = WindrvFs_Open(fcb, &name, writing, &e);
	if (r < 0) return r;
	put_fcb(fcb, &e);
	return 0;
}

static int do_create(DWORD req)
{
	WindrvName name;
	WindrvEntry e;
	DWORD fcb = get_ptr(req + 22, 96);
	int r;

	if (!fcb || !get_name(req + 14, &name)) return WFS_INVALIDPRM;
	// Offset 18 is zero for _NEWFILE, which must not replace a file.
	r = WindrvFs_Create(fcb, &name, Memory_ReadB(req + 13), get_long(req + 18) != 0, &e);
	if (r < 0) return r;
	put_fcb(fcb, &e);
	put_long(fcb + 6, 0);	// the mode is 3 already: created, read and write
	return 0;
}

static int do_read(DWORD req)
{
	static BYTE buf[0x10000];
	DWORD fcb = get_ptr(req + 22, 96);
	DWORD dst = get_long(req + 14) & 0x00ffffff;
	DWORD left = get_long(req + 18);
	DWORD pos, total = 0;

	if (!fcb) return WFS_INVALIDPRM;
	pos = get_long(fcb + 6);
	while (left > 0) {
		DWORD want = left < sizeof(buf) ? left : (DWORD)sizeof(buf);
		int i, n = WindrvFs_Read(fcb, pos, buf, want);

		if (n < 0) return total ? (int)total : n;	// the position has moved
		if (n == 0) break;
		// The size asked for may exceed the file, and the buffer with it.
		if (dst >= BUFFER_END || (DWORD)n > BUFFER_END - dst) return WFS_INVALIDPRM;
		for (i = 0; i < n; i++) Memory_WriteB(dst++, buf[i]);
		pos += (DWORD)n;
		total += (DWORD)n;
		left -= (DWORD)n;
		put_long(fcb + 6, pos);
	}
	return (int)total;
}

static int do_write(DWORD req)
{
	static BYTE buf[0x10000];
	DWORD fcb = get_ptr(req + 22, 96);
	DWORD src = get_long(req + 14) & 0x00ffffff;
	DWORD left = get_long(req + 18);
	DWORD end = src < BUFFER_END ? BUFFER_END : 0x01000000;
	DWORD pos, total = 0;
	int r;

	if (!fcb) return WFS_INVALIDPRM;
	pos = get_long(fcb + 6);
	if (left == 0) {	// cut the file off here
		r = WindrvFs_Truncate(fcb, pos);
		if (r == 0) put_long(fcb + 64, pos);
		return r;
	}
	// Reading registers could have side effects
	if ((src >= BUFFER_END && src < ROM_START) || left > end - src) return WFS_INVALIDPRM;
	while (left > 0) {
		DWORD n = left < sizeof(buf) ? left : (DWORD)sizeof(buf);

		get_bytes(src, buf, (int)n);
		r = WindrvFs_Write(fcb, pos, buf, n);
		if (r < 0) return total ? (int)total : r;
		src += (DWORD)r;
		pos += (DWORD)r;
		total += (DWORD)r;
		left -= (DWORD)r;
		put_long(fcb + 6, pos);
		if (pos > get_long(fcb + 64)) put_long(fcb + 64, pos);
		if ((DWORD)r < n) break;	// disk full
	}
	return (int)total;
}

static int do_seek(DWORD req)
{
	DWORD fcb = get_ptr(req + 22, 96);
	long long pos = (int)get_long(req + 18);
	int size;

	if (!fcb) return WFS_INVALIDPRM;
	size = WindrvFs_Size(fcb);
	if (size < 0) return size;
	switch (Memory_ReadB(req + 13)) {
	case 0: break;
	case 1: pos += get_long(fcb + 6); break;
	case 2: pos += size; break;
	default: return WFS_INVALIDPRM;
	}
	if (pos < 0 || pos > size) return WFS_CANTSEEK;
	put_long(fcb + 6, (DWORD)pos);
	return (int)pos;
}

static int do_timestamp(DWORD req)
{
	DWORD fcb = get_ptr(req + 22, 96);

	if (!fcb) return WFS_INVALIDPRM;
	if (get_long(req + 18) != 0) {
		WORD date = get_word(req + 18), time = get_word(req + 20);
		int r = WindrvFs_SetTime(fcb, date, time);

		if (r < 0) return r;
		put_word(fcb + 58, time);
		put_word(fcb + 60, date);
		return 0;
	}
	return (int)(((DWORD)get_word(fcb + 60) << 16) | get_word(fcb + 58));
}

static int do_capacity(DWORD req)
{
	const DWORD cluster = SECTORS_PER_CLUSTER * BYTES_PER_SECTOR;
	DWORD p = get_ptr(req + 14, 8);
	uint64_t n = 0;

	if (!p) return WFS_INVALIDPRM;
	// 65535 clusters of 32 KB, just short of 2 GB, are the most there can be
	if (WindrvFs_IsWritable()) n = WindrvFs_FreeSpace() / cluster;
	if (n > 0xffff) n = 0xffff;
	put_word(p, (WORD)n);
	put_word(p + 2, 0xffff);
	put_word(p + 4, SECTORS_PER_CLUSTER);
	put_word(p + 6, BYTES_PER_SECTOR);
	return (int)((DWORD)n * cluster);
}

static int do_drive_control(DWORD req)
{
	BYTE status;

	switch (Memory_ReadB(req + 13)) {
	case 0: case 9:
		// eject inhibited, then inserted, or not ready
		status = WindrvFs_HasRoot() ? 0x40 | 0x02 : 0x40 | 0x04;
		if (WindrvFs_HasRoot() && !WindrvFs_IsWritable()) status |= 0x08;
		Memory_WriteB(req + 13, status);
		return status;
	case 1: case 2: case 3: case 4: case 5: case 6: case 7:
		return 0;
	case 8:
		return 1;
	default:
		return WFS_INVALIDFUNC;
	}
}

// Parameters of a made-up FAT disk: one cluster each for the reserved area,
// the FAT and the root directory. The buffer starts at offset 2 of the DPB.
static int do_dpb(DWORD req)
{
	DWORD p = get_ptr(req + 14, 21);

	if (!p) return WFS_INVALIDPRM;
	put_word(p, BYTES_PER_SECTOR);
	Memory_WriteB(p + 2, SECTORS_PER_CLUSTER - 1);
	Memory_WriteB(p + 3, 6);	// log2(SECTORS_PER_CLUSTER)
	put_word(p + 4, SECTORS_PER_CLUSTER);
	Memory_WriteB(p + 6, 1);
	Memory_WriteB(p + 7, SECTORS_PER_CLUSTER);
	put_word(p + 8, SECTORS_PER_CLUSTER * BYTES_PER_SECTOR / 32);
	put_word(p + 10, SECTORS_PER_CLUSTER * 3);
	put_word(p + 12, 0xffff);
	put_word(p + 14, SECTORS_PER_CLUSTER * 2);
	Memory_WriteB(p + 20, MEDIA_REMOTE);
	return 0;
}

static int do_ioctrl(DWORD req)
{
	static const char id[] = "WindrvXM";
	DWORD p = get_long(req + 14);
	int i;

	switch (get_word(req + 18)) {
	case 0:			// media byte
		if (!(p = get_ptr(req + 14, 2))) return WFS_INVALIDPRM;
		put_word(p, MEDIA_REMOTE);
		return 0;
	case 1:
		if (!(p = get_ptr(req + 14, 4))) return WFS_INVALIDPRM;
		put_long(p, 0xffffffff);
		return 0;
	case 2:			// the parameter is a value here
		return (p == 0xffffffff || p <= 1) ? 0 : WFS_NOTIOCTRL;
	case 0xffff:		// is the driver there?
		if (!(p = get_ptr(req + 14, 8))) return WFS_INVALIDPRM;
		for (i = 0; i < 8; i++) Memory_WriteB(p + (DWORD)i, (BYTE)id[i]);
		return 0;
	default:
		return WFS_NOTIOCTRL;
	}
}

static int run_command(DWORD req)
{
	WindrvName name, to;
	BYTE cmd = Memory_ReadB(req + 2) & 0x7f;	// bit 7: verify after writing

	if (cmd == 0x40) {
		Memory_WriteB(req + 13, WindrvFs_HasRoot() ? 1 : 0);
		return 0;
	}
	if (Memory_ReadB(req + 1) != 0) return WFS_FATAL_INVALIDUNIT;
	switch (cmd) {
	case 0x41: return get_name(req + 14, &name) ? WindrvFs_CheckDir(&name) : WFS_INVALIDPRM;
	case 0x42: return get_name(req + 14, &name) ? WindrvFs_MakeDir(&name) : WFS_INVALIDPRM;
	case 0x43: return get_name(req + 14, &name) ? WindrvFs_RemoveDir(&name) : WFS_INVALIDPRM;
	case 0x44:
		if (!get_name(req + 14, &name) || !get_name(req + 18, &to)) return WFS_INVALIDPRM;
		return WindrvFs_Rename(&name, &to);
	case 0x45: return get_name(req + 14, &name) ? WindrvFs_Delete(&name) : WFS_INVALIDPRM;
	case 0x46: {
		BYTE attr = Memory_ReadB(req + 13);
		if (!get_name(req + 14, &name)) return WFS_INVALIDPRM;
		return attr == 0xff ? WindrvFs_GetAttr(&name) : WindrvFs_SetAttr(&name, attr);
	}
	case 0x47: return do_files(req);
	case 0x48: return do_nfiles(req);
	case 0x49: return do_create(req);
	case 0x4a: return do_open(req);
	case 0x4b: return WindrvFs_Close(get_ptr(req + 22, 96));
	case 0x4c: return do_read(req);
	case 0x4d: return do_write(req);
	case 0x4e: return do_seek(req);
	case 0x4f: return do_timestamp(req);
	case 0x50: return do_capacity(req);
	case 0x51: return do_drive_control(req);
	case 0x52: return do_dpb(req);
	case 0x53:				// there are no sectors to read or write
	case 0x54: return WFS_INVALIDPRM;
	case 0x55: return do_ioctrl(req);
	case 0x56: return 0;			// flush
	case 0x57: return WindrvFs_HasRoot() ? 0 : WFS_INVALIDFUNC;
	case 0x58: return 0;			// Human68k does the locking itself
	default: return WFS_FATAL_INVALIDCOMMAND;
	}
}

// Runs the request at A5. Returns its error code (0: none).
static WORD execute(void)
{
	DWORD req = m68000_get_reg(M68K_A5) & 0x00ffffff;
	WORD error = 0;
	int r;

	if (!in_ram(req, 26)) return 0x5003;
	r = run_command(req);
	switch (r) {
	case WFS_FATAL_INVALIDUNIT:    error = 0x5001; break;
	case WFS_FATAL_INVALIDCOMMAND: error = 0x5003; break;
	case WFS_FATAL_WRITEPROTECT:   error = 0x700d; break;
	case WFS_FATAL_MEDIAOFFLINE:   error = 0x7002; break;
	default: break;
	}
	Memory_WriteB(req + 3, (BYTE)error);
	Memory_WriteB(req + 4, (BYTE)(error >> 8));
	if ((Memory_ReadB(req + 2) & 0x7f) == 0x40) return error;	// offset 18 is not a result there
	// The result shares its place with a parameter. Errors with a retry option
	// ($2000) must leave it, or the retry would run with a broken request.
	if (!error) put_long(req + 18, (DWORD)r);
	else if (!(error & 0x2000)) put_long(req + 18, (DWORD)WFS_INVALIDFUNC);
	return error;
}

// ---- Ports ----

// Guest code usually runs on the main thread, where the menu is, but the
// monitor socket steps the CPU on a thread of its own (TRACE, STEPTO).
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOCK()   pthread_mutex_lock(&s_lock)
#define UNLOCK() pthread_mutex_unlock(&s_lock)

BYTE FASTCALL WINDRV_Read(DWORD adr)
{
	if (adr == WINDRV_PORT0) {
		// 'Y': WindrvXM (and Windrv) available, 'X': there but switched off
		return WINDRV_IsActive() ? 'Y' : 'X';
	}
	return m68000_get_reg(M68K_D0) == HANDLE_DONE ? 1 : 0xff;
}

void FASTCALL WINDRV_Write(DWORD adr, BYTE data)
{
	WORD error;

	if (adr != WINDRV_PORT0 && data != 0x00) return;	// $FF releases the handle: nothing is held
	LOCK();
	error = execute();
	UNLOCK();
	if (adr == WINDRV_PORT0) {
		m68000_set_reg(M68K_D0, error);
	} else {
		m68000_set_reg(M68K_D0, HANDLE_DONE);
	}
}

void WINDRV_Reset(void)
{
	LOCK();
	WindrvFs_Reset();
	UNLOCK();
}

int WINDRV_SetFolder(const char* path)
{
	int r;

	LOCK();
	r = WindrvFs_SetRoot(path);
	UNLOCK();
	return r;
}

void WINDRV_ClearFolder(void)
{
	LOCK();
	WindrvFs_ClearRoot();
	UNLOCK();
}

int WINDRV_IsActive(void)
{
	int r;

	LOCK();
	r = WindrvFs_HasRoot();
	UNLOCK();
	return r;
}

void WINDRV_SetWritable(int writable)
{
	LOCK();
	WindrvFs_SetWritable(writable);
	UNLOCK();
}
