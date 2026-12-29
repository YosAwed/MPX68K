// ---------------------------------------------------------------------------------------
//  WINDRV_FS.C - host folder seen as a Human68k remote drive
//
//  The guest can only reach what listing the shared folder turns up. A path is
//  followed one directory at a time: each directory is listed, its names are
//  converted to Human68k names, and the entry whose converted name matches is
//  opened relative to the directory. "." and ".." are not in the listings, and
//  symbolic links are neither listed nor followed, so there is no way out of
//  the folder. Names starting with '.' (.DS_Store and the like) are not listed.
//
//  Only a new file, directory or name takes its host name from the guest. It
//  has to read back as the very name that was asked for, which excludes
//  separators, leading periods and control characters, and it never replaces
//  something the guest cannot see.
// ---------------------------------------------------------------------------------------

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "windrv_fs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <iconv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define STEM_MAX     18
#define EXT_MAX      3
#define DIR_MAX      65000	// a search position is a 16-bit number
#define SUFFIX_MAX   1296	// @0 to @ZZ
#define SEARCH_MAX   32
#define FILE_MAX     100

typedef struct {
	char*   host;
	uint8_t human[WFS_NAME_SIZE];
	uint8_t isDir;
} HostName;

typedef struct {
	HostName* v;
	int count;
} HostList;

// Names given to entries whose own name could not be used, by directory. They
// stay with the entry: were they worked out anew each time, deleting one file
// would hand its neighbour's name to the next, and a guest working through a
// list of names would hit the wrong files.
typedef struct Aliases {
	struct Aliases* next;
	dev_t dev;
	ino_t ino;
	HostName* v;		// sorted by host name; includes entries now gone
	int count;
} Aliases;

typedef struct {
	uint32_t id;		// 0: free
	WindrvEntry* v;
	int count;
} Search;

typedef struct {
	uint32_t key;		// 0: free
	int fd;
} OpenFile;

static int s_root = -1;
static int s_writable = 0;
static char s_label[256];
static Search s_search[SEARCH_MAX];
static uint32_t s_nextSearch = 1;
static OpenFile s_file[FILE_MAX];
static Aliases* s_aliases;

// -----------------------------------------------------------------------
//   Names
// -----------------------------------------------------------------------

static int sjis_lead(uint8_t c)
{
	return (c >= 0x81 && c <= 0x9f) || (c >= 0xe0 && c <= 0xfc);
}

// Folds ASCII letters to upper case, leaving second bytes of kanji alone.
static void fold(uint8_t* s, size_t len)
{
	size_t i;
	for (i = 0; i < len; i++) {
		if (sjis_lead(s[i])) {
			i++;
		} else if (s[i] >= 'a' && s[i] <= 'z') {
			s[i] = (uint8_t)(s[i] - 'a' + 'A');
		}
	}
}

static int same_name(const uint8_t* a, const uint8_t* b)
{
	uint8_t x[WFS_NAME_SIZE], y[WFS_NAME_SIZE];
	size_t n = strlen((const char*)a);

	if (n >= WFS_NAME_SIZE || strlen((const char*)b) != n) return 0;
	memcpy(x, a, n);
	memcpy(y, b, n);
	fold(x, n);
	fold(y, n);
	return memcmp(x, y, n) == 0;
}

// Decodes one UTF-8 character. Returns its length; malformed input counts as
// one byte of U+FFFD.
static int utf8_decode(const char* s, uint32_t* cp)
{
	const uint8_t* p = (const uint8_t*)s;
	int n, i;

	if (p[0] < 0x80) { *cp = p[0]; return 1; }
	if (p[0] >= 0xc2 && p[0] <= 0xdf) { *cp = p[0] & 0x1f; n = 2; }
	else if ((p[0] & 0xf0) == 0xe0) { *cp = p[0] & 0x0f; n = 3; }
	else if (p[0] >= 0xf0 && p[0] <= 0xf4) { *cp = p[0] & 0x07; n = 4; }
	else { *cp = 0xfffd; return 1; }
	for (i = 1; i < n; i++) {
		if ((p[i] & 0xc0) != 0x80) { *cp = 0xfffd; return 1; }
		*cp = (*cp << 6) | (p[i] & 0x3f);
	}
	return n;
}

// macOS may store が as か + U+3099. Returns the single character, or 0 when
// the two do not combine.
static uint32_t kana_compose(uint32_t base, uint32_t mark)
{
	uint32_t kata = (base >= 0x30a1 && base <= 0x30fa) ? 0x60 : 0;
	uint32_t h = base - kata;

	if (mark == 0x3099) {
		if (h == 0x3046) return 0x3094 + kata;				// う
		if (h >= 0x304b && h <= 0x3061 && (h & 1)) return base + 1;	// か - ち
		if (h == 0x3064 || h == 0x3066 || h == 0x3068) return base + 1;	// つ て と
		if (h >= 0x306f && h <= 0x307b && (h - 0x306f) % 3 == 0) return base + 1;
		if (base == 0x309d || base == 0x30fd) return base + 1;		// ゝ ヽ
	} else if (mark == 0x309a) {
		if (h >= 0x306f && h <= 0x307b && (h - 0x306f) % 3 == 0) return base + 2;
	}
	return 0;
}

// Converts one character. Returns the number of bytes, 0 if there is none.
static int to_sjis(uint32_t cp, uint8_t out[2])
{
	static iconv_t cd = (iconv_t)-1;
	char in[4], res[8];
	char *pi = in, *po = res;
	size_t ni, no = sizeof(res);

	if (cp < 0x80) { out[0] = (uint8_t)cp; return 1; }
	// The same characters under the code points CP932 does not use
	switch (cp) {
	case 0x301c: cp = 0xff5e; break;	// wave dash
	case 0x2212: cp = 0xff0d; break;	// minus sign
	case 0x2016: cp = 0x2225; break;	// double vertical line
	case 0x2014: cp = 0x2015; break;	// em dash
	default: break;
	}
	if (cp < 0x800) {
		in[0] = (char)(0xc0 | (cp >> 6));
		in[1] = (char)(0x80 | (cp & 0x3f));
		ni = 2;
	} else if (cp < 0x10000) {
		in[0] = (char)(0xe0 | (cp >> 12));
		in[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
		in[2] = (char)(0x80 | (cp & 0x3f));
		ni = 3;
	} else {
		return 0;
	}
	if (cd == (iconv_t)-1) {
		cd = iconv_open("CP932", "UTF-8");
		if (cd == (iconv_t)-1) return 0;
	}
	iconv(cd, NULL, NULL, NULL, NULL);
	// A nonzero count means it substituted something similar.
	if (iconv(cd, &pi, &ni, &po, &no) != 0 || ni != 0) return 0;
	if (po - res == 1 && ((uint8_t)res[0] < 0x80 ||
	                      ((uint8_t)res[0] >= 0xa1 && (uint8_t)res[0] <= 0xdf))) {
		out[0] = (uint8_t)res[0];
		return 1;
	}
	if (po - res == 2 && sjis_lead((uint8_t)res[0]) && (uint8_t)res[1] >= 0x40) {
		out[0] = (uint8_t)res[0];
		out[1] = (uint8_t)res[1];
		return 2;
	}
	return 0;
}

// Appends the converted form of host[0..len) to out, at most max bytes and
// never half a character. Clears *exact if anything was replaced or cut.
static int convert_part(const char* host, size_t len, uint8_t* out, int max, int* exact)
{
	size_t i = 0;
	int n = 0;

	while (i < len) {
		uint32_t cp, mark, joined;
		uint8_t c[2];
		int k;

		i += (size_t)utf8_decode(host + i, &cp);
		if (i < len) {
			int m = utf8_decode(host + i, &mark);
			joined = kana_compose(cp, mark);
			if (joined) {
				cp = joined;
				i += (size_t)m;
			}
		}
		if (cp >= 0x300 && cp <= 0x36f) {	// accents: keep the letter only
			*exact = 0;
			continue;
		}
		k = to_sjis(cp, c);
		if (k == 0 || (k == 1 && (c[0] <= 0x20 || c[0] == 0x7f || strchr("\"*?/\\:<>|,;", c[0])))) {
			c[0] = '_';
			k = 1;
			*exact = 0;
		}
		if (n + k > max) {
			*exact = 0;
			break;
		}
		memcpy(out + n, c, (size_t)k);
		n += k;
	}
	return n;
}

int WindrvFs_ConvertName(const char* host, int suffix, uint8_t out[WFS_NAME_SIZE])
{
	size_t len = strlen(host);
	const char* dot = strrchr(host, '.');
	size_t stemLen;
	uint8_t tail[4];
	int tailLen = 0, exact = 1, n, extLen;

	out[0] = '\0';
	if (len == 0 || host[0] == '.' || suffix >= SUFFIX_MAX) return -1;
	stemLen = dot ? (size_t)(dot - host) : len;
	if (suffix >= 0) {
		static const char digit[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
		tail[tailLen++] = '@';
		if (suffix >= 36) tail[tailLen++] = (uint8_t)digit[suffix / 36];
		tail[tailLen++] = (uint8_t)digit[suffix % 36];
		exact = 0;
	}
	n = convert_part(host, stemLen, out, STEM_MAX - tailLen, &exact);
	if (n == 0) return -1;
	if (out[0] == '-') {		// would read as a command switch
		out[0] = '_';
		exact = 0;
	}
	memcpy(out + n, tail, (size_t)tailLen);
	n += tailLen;
	if (dot) {
		out[n] = '.';
		extLen = convert_part(dot + 1, len - stemLen - 1, out + n + 1, EXT_MAX, &exact);
		if (extLen > 0) n += 1 + extLen;
		else exact = 0;
	}
	out[n] = '\0';
	return exact;
}

// -----------------------------------------------------------------------
//   Directories
// -----------------------------------------------------------------------

static void list_free(HostList* list)
{
	int i;
	for (i = 0; i < list->count; i++) free(list->v[i].host);
	free(list->v);
	list->v = NULL;
	list->count = 0;
}

static int by_host(const void* a, const void* b)
{
	return strcmp(((const HostName*)a)->host, ((const HostName*)b)->host);
}

// Set of names taken in one directory (open addressing)
typedef struct {
	const uint8_t** slot;
	uint32_t mask;
} NameSet;

static uint32_t name_hash(const uint8_t* name)
{
	uint8_t s[WFS_NAME_SIZE];
	size_t n = strlen((const char*)name), i;
	uint32_t h = 2166136261u;

	memcpy(s, name, n);
	fold(s, n);
	for (i = 0; i < n; i++) h = (h ^ s[i]) * 16777619u;
	return h;
}

// Takes a name, which must stay where it is. Returns 0 if it is taken already.
static int name_take(NameSet* set, const uint8_t* name)
{
	uint32_t h = name_hash(name) & set->mask;

	while (set->slot[h]) {
		if (same_name(set->slot[h], name)) return 0;
		h = (h + 1) & set->mask;
	}
	set->slot[h] = name;
	return 1;
}

static void aliases_clear(void)
{
	while (s_aliases) {
		Aliases* a = s_aliases;
		HostList list = { a->v, a->count };
		s_aliases = a->next;
		list_free(&list);
		free(a);
	}
}

static Aliases* aliases_find(const struct stat* st)
{
	Aliases* a;
	for (a = s_aliases; a; a = a->next) {
		if (a->dev == st->st_dev && a->ino == st->st_ino) return a;
	}
	return NULL;
}

static HostName* host_find(HostName* v, int count, const char* host)
{
	HostName key;
	key.host = (char*)host;
	return count ? bsearch(&key, v, (size_t)count, sizeof(*v), by_host) : NULL;
}

// Frees a name for something new. Only entries that are gone can still hold it.
static void aliases_release(int dir, const uint8_t* name)
{
	struct stat st;
	Aliases* a = fstat(dir, &st) == 0 ? aliases_find(&st) : NULL;
	int i;

	for (i = 0; a && i < a->count; i++) {
		if (same_name(a->v[i].human, name)) a->v[i].human[0] = '\0';
	}
}

// Forgets entries that are gone. Returns whether there were any.
static int aliases_prune(Aliases* a, const HostList* list)
{
	int i, kept = 0, had = a->count;

	for (i = 0; i < had; i++) {
		if (host_find(list->v, list->count, a->v[i].host)) a->v[kept++] = a->v[i];
		else free(a->v[i].host);
	}
	a->count = kept;
	return kept < had;
}

// Remembers the names of the entries marked in alias[], next to those of
// entries that are gone.
static int aliases_store(const struct stat* st, const HostList* list, const uint8_t* alias)
{
	Aliases* a = aliases_find(st);
	HostList all = { NULL, 0 };
	int i, changed = 0;

	for (i = 0; i < list->count; i++) {
		HostName* old;
		if (!alias[i]) continue;
		old = a ? host_find(a->v, a->count, list->v[i].host) : NULL;
		if (!old) changed = 1;
		else if (strcmp((char*)old->human, (char*)list->v[i].human)) changed = 1;
	}
	if (!changed) return 1;
	if (!a) {
		a = calloc(1, sizeof(*a));
		if (!a) return 0;
		a->dev = st->st_dev;
		a->ino = st->st_ino;
		a->next = s_aliases;
		s_aliases = a;
	}
	all.v = malloc((size_t)(a->count + list->count) * sizeof(*all.v));
	if (!all.v) return 0;
	for (i = 0; i < list->count; i++) {
		if (!alias[i]) continue;
		all.v[all.count] = list->v[i];
		all.v[all.count].host = strdup(list->v[i].host);
		if (!all.v[all.count].host) {
			list_free(&all);
			return 0;
		}
		all.count++;
	}
	for (i = 0; i < a->count; i++) {
		if (host_find(list->v, list->count, a->v[i].host)) free(a->v[i].host);
		else all.v[all.count++] = a->v[i];
	}
	free(a->v);
	qsort(all.v, (size_t)all.count, sizeof(*all.v), by_host);
	a->v = all.v;
	a->count = all.count;
	return 1;
}

// Gives every entry a name of its own. Names given before go first: the guest
// may still hold them, even if the host has since added a file really called
// that. Then come names that need no change, so that a new shortened name never
// takes the place of a real one. A shortened name is not given to another entry
// when its own is gone, but a file really called that may have it.
static int assign_names(HostList* list, const struct stat* dir)
{
	Aliases* known = aliases_find(dir);
	NameSet set;
	uint8_t *done, *alias;
	uint32_t size = 16;
	int i, k, ok, kept = 0;

	while (size < ((uint32_t)list->count + (uint32_t)(known ? known->count : 0)) * 2) size *= 2;
	set.slot = calloc(size, sizeof(*set.slot));
	set.mask = size - 1;
	done = calloc((size_t)list->count + 1, 1);
	alias = calloc((size_t)list->count + 1, 1);
	if (!set.slot || !done || !alias) {
		free(set.slot);
		free(done);
		free(alias);
		return 0;
	}
	for (i = 0; known && i < list->count; i++) {
		HostName* old = host_find(known->v, known->count, list->v[i].host);
		if (!old || !old->human[0]) continue;
		memcpy(list->v[i].human, old->human, sizeof(old->human));
		done[i] = alias[i] = (uint8_t)name_take(&set, list->v[i].human);
	}
	for (i = 0; i < list->count; i++) {
		if (!done[i] && WindrvFs_ConvertName(list->v[i].host, -1, list->v[i].human) == 1)
			done[i] = (uint8_t)name_take(&set, list->v[i].human);
	}
	for (i = 0; known && i < known->count; i++) {
		HostName* k2 = &known->v[i];
		if (!k2->human[0] || host_find(list->v, list->count, k2->host)) continue;
		// Lost to a real name: it must not claim it back if it returns.
		if (!name_take(&set, k2->human)) k2->human[0] = '\0';
	}
	for (i = 0; i < list->count; i++) {
		for (k = -1; !done[i] && k < SUFFIX_MAX; k++) {
			if (WindrvFs_ConvertName(list->v[i].host, k, list->v[i].human) < 0) break;
			done[i] = alias[i] = (uint8_t)name_take(&set, list->v[i].human);
		}
	}
	for (i = 0; i < list->count && done[i]; i++) {}
	if (i < list->count && known && aliases_prune(known, list)) {
		// Out of suffixes: only now are names of entries that are gone reused.
		free(set.slot);
		free(done);
		free(alias);
		return assign_names(list, dir);
	}
	ok = aliases_store(dir, list, alias);
	for (i = 0; i < list->count; i++) {
		if (done[i]) list->v[kept++] = list->v[i];
		else free(list->v[i].host);
	}
	list->count = kept;
	free(set.slot);
	free(done);
	free(alias);
	return ok;
}

// Lists the files and directories in an open directory.
static int list_dir(int dirfd, HostList* list)
{
	int cap = 0, ok = 1;
	int fd = openat(dirfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	DIR* d;
	struct dirent* e;
	struct stat dirst;

	list->v = NULL;
	list->count = 0;
	if (fd < 0) return 0;
	d = fdopendir(fd);
	if (!d) {
		close(fd);
		return 0;
	}
	while (list->count < DIR_MAX && (e = readdir(d)) != NULL) {
		struct stat st;
		int isDir;

		if (e->d_name[0] == '.') continue;
		if (e->d_type == DT_DIR) {
			isDir = 1;
		} else if (e->d_type == DT_REG) {
			isDir = 0;
		} else if (e->d_type == DT_UNKNOWN &&
		           fstatat(dirfd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
		           (S_ISDIR(st.st_mode) || S_ISREG(st.st_mode))) {
			isDir = S_ISDIR(st.st_mode);
		} else {
			continue;
		}
		if (list->count == cap) {
			HostName* v;
			cap = cap ? cap * 2 : 64;
			v = realloc(list->v, (size_t)cap * sizeof(*v));
			if (!v) { ok = 0; break; }
			list->v = v;
		}
		list->v[list->count].host = strdup(e->d_name);
		if (!list->v[list->count].host) { ok = 0; break; }
		list->v[list->count].isDir = (uint8_t)isDir;
		list->count++;
	}
	closedir(d);
	if (ok && list->count) {
		qsort(list->v, (size_t)list->count, sizeof(*list->v), by_host);
		ok = fstat(dirfd, &dirst) == 0 && assign_names(list, &dirst);
	}
	if (!ok) list_free(list);
	return ok;
}

static void fill_entry(const struct stat* st, const uint8_t* name, WindrvEntry* out)
{
	struct tm tm;
	time_t t = st->st_mtime;

	memset(out, 0, sizeof(*out));
	out->attr = S_ISDIR(st->st_mode) ? WFS_ATTR_DIRECTORY : WFS_ATTR_ARCHIVE;
	if (!(st->st_mode & S_IWUSR)) out->attr |= WFS_ATTR_READONLY;
	if (S_ISREG(st->st_mode))
		out->size = st->st_size > 0x7fffffff ? 0x7fffffff : (uint32_t)st->st_size;
	// Human68k counts years from 1980 up to 2079
	if (localtime_r(&t, &tm) && tm.tm_year >= 80 && tm.tm_year < 180) {
		out->date = (uint16_t)(((tm.tm_year - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
		out->time = (uint16_t)((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec >> 1));
	}
	strcpy((char*)out->name, (const char*)name);
}

// Opens the directory a path names. Returns a descriptor or an error;
// *isRoot tells whether it is the shared folder itself.
static int open_path(const WindrvName* name, int* isRoot)
{
	size_t i = 0;
	int fd;

	*isRoot = 1;
	if (s_root < 0) return WFS_FATAL_MEDIAOFFLINE;
	fd = openat(s_root, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0) return WFS_DIRNOTFND;
	for (;;) {
		uint8_t part[WFS_NAME_SIZE];
		size_t n = 0;
		HostList list;
		int k, next = -1;

		while (i < sizeof(name->path) &&
		       (name->path[i] == 0x09 || name->path[i] == '\\' || name->path[i] == '/')) i++;
		if (i >= sizeof(name->path) || name->path[i] == '\0') return fd;
		while (i < sizeof(name->path) && name->path[i] != '\0' &&
		       name->path[i] != 0x09 && name->path[i] != '\\' && name->path[i] != '/') {
			int k2 = sjis_lead(name->path[i]) && i + 1 < sizeof(name->path) &&
			         name->path[i + 1] != '\0' ? 2 : 1;
			if (n + (size_t)k2 >= sizeof(part)) {
				close(fd);
				return WFS_DIRNOTFND;
			}
			while (k2--) part[n++] = name->path[i++];
		}
		part[n] = '\0';
		if (!list_dir(fd, &list)) {
			close(fd);
			return WFS_DIRNOTFND;
		}
		for (k = 0; k < list.count; k++) {
			if (list.v[k].isDir && same_name(list.v[k].human, part)) {
				next = openat(fd, list.v[k].host, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
				break;
			}
		}
		list_free(&list);
		close(fd);
		if (next < 0) return WFS_DIRNOTFND;
		fd = next;
		*isRoot = 0;
	}
}

// The stem and extension a request asks for, folded
typedef struct {
	uint8_t stem[STEM_MAX];
	int stemLen;
	uint8_t ext[EXT_MAX];
	int extLen;
} Pattern;

static void make_pattern(const WindrvName* name, Pattern* p)
{
	int i;

	memcpy(p->stem, name->name, 8);
	memcpy(p->stem + 8, name->add, 10);
	for (i = 8; i < STEM_MAX && p->stem[i] != '\0'; i++) {}
	while (i > 0 && (p->stem[i - 1] == ' ' || p->stem[i - 1] == '\0')) i--;
	p->stemLen = i;
	memcpy(p->ext, name->ext, EXT_MAX);
	for (i = EXT_MAX; i > 0 && (p->ext[i - 1] == ' ' || p->ext[i - 1] == '\0'); i--) {}
	p->extLen = i;
	fold(p->stem, (size_t)p->stemLen);
	fold(p->ext, (size_t)p->extLen);
}

// '?' stands for any byte or, past the end of the name, for none. '*' stands
// for the rest.
static int match_part(const uint8_t* pat, int patLen, const uint8_t* s, int len)
{
	int i;
	for (i = 0; i < patLen; i++) {
		if (pat[i] == '*') return 1;
		if (pat[i] == '?') continue;
		if (i >= len || pat[i] != s[i]) return 0;
	}
	return len <= patLen;
}

static int match(const Pattern* p, const uint8_t* human)
{
	uint8_t s[WFS_NAME_SIZE];
	int len = (int)strlen((const char*)human), dot, i;

	memcpy(s, human, (size_t)len);
	fold(s, (size_t)len);
	// '.' is never the second byte of a kanji
	for (dot = len, i = 0; i < len; i++) if (s[i] == '.') dot = i;
	if (!match_part(p->ext, p->extLen, s + dot + 1, dot < len ? len - dot - 1 : 0)) return 0;
	// "*" reaches us as eight '?'; it must cover names longer than that too.
	if (p->stemLen == 8 && p->stem[7] == '?' && dot > 8)
		return match_part(p->stem, 8, s, 8);
	return match_part(p->stem, p->stemLen, s, dot);
}

static int has_wildcard(const Pattern* p)
{
	return memchr(p->stem, '?', (size_t)p->stemLen) || memchr(p->stem, '*', (size_t)p->stemLen) ||
	       memchr(p->ext, '?', (size_t)p->extLen) || memchr(p->ext, '*', (size_t)p->extLen);
}

// Finds the one entry a request names. Returns its index, or -1.
static int find_entry(const HostList* list, const Pattern* pat)
{
	int i;
	for (i = 0; i < list->count; i++) {
		if (match(pat, list->v[i].human)) return i;
	}
	return -1;
}

// Finds the one entry a request names and opens it with O_RDONLY or O_RDWR.
// Returns a descriptor.
static int open_entry(const WindrvName* name, int mode, WindrvEntry* out)
{
	Pattern pat;
	HostList list;
	struct stat st;
	int isRoot, i, fd = WFS_FILENOTFND;
	int dir = open_path(name, &isRoot);

	if (dir < 0) return dir;
	make_pattern(name, &pat);
	if (pat.stemLen == 0 || has_wildcard(&pat) || !list_dir(dir, &list)) {
		close(dir);
		return WFS_FILENOTFND;
	}
	i = find_entry(&list, &pat);
	if (i >= 0) {
		// O_NONBLOCK: it may have become a FIFO since it was listed
		fd = openat(dir, list.v[i].host, mode | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) {
			fd = errno == ENOENT ? WFS_FILENOTFND : WFS_CANTACCESS;
		} else if (fstat(fd, &st) != 0 || !(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))) {
			close(fd);
			fd = WFS_CANTACCESS;
		} else {
			fill_entry(&st, list.v[i].human, out);
		}
	}
	list_free(&list);
	close(dir);
	return fd;
}

// -----------------------------------------------------------------------
//   Shared folder
// -----------------------------------------------------------------------

static void search_free(Search* s)
{
	free(s->v);
	memset(s, 0, sizeof(*s));
}

void WindrvFs_Reset(void)
{
	int i;
	for (i = 0; i < SEARCH_MAX; i++) search_free(&s_search[i]);
	for (i = 0; i < FILE_MAX; i++) {
		if (s_file[i].key) close(s_file[i].fd);
		s_file[i].key = 0;
	}
	aliases_clear();
}

int WindrvFs_SetRoot(const char* path)
{
	const char* end;
	const char* base;
	size_t n;
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	if (fd < 0) return 0;
	WindrvFs_ClearRoot();
	s_root = fd;
	s_writable = 0;
	end = path + strlen(path);
	while (end > path && end[-1] == '/') end--;
	for (base = end; base > path && base[-1] != '/'; base--) {}
	n = (size_t)(end - base);
	if (n >= sizeof(s_label)) n = sizeof(s_label) - 1;
	memcpy(s_label, base, n);
	s_label[n] = '\0';
	return 1;
}

void WindrvFs_ClearRoot(void)
{
	WindrvFs_Reset();
	if (s_root >= 0) close(s_root);
	s_root = -1;
	s_writable = 0;
}

int WindrvFs_HasRoot(void)
{
	return s_root >= 0;
}

void WindrvFs_SetWritable(int writable)
{
	s_writable = s_root >= 0 && writable;
}

int WindrvFs_IsWritable(void)
{
	return s_writable;
}

uint64_t WindrvFs_FreeSpace(void)
{
	struct statvfs v;

	if (s_root < 0 || fstatvfs(s_root, &v) != 0) return 0;
	return (uint64_t)v.f_bavail * v.f_frsize;
}

// What stands in the way of a change, or 0
static int check_writable(void)
{
	if (s_root < 0) return WFS_FATAL_MEDIAOFFLINE;
	return s_writable ? 0 : WFS_FATAL_WRITEPROTECT;
}

// -----------------------------------------------------------------------
//   Requests
// -----------------------------------------------------------------------

int WindrvFs_CheckDir(const WindrvName* name)
{
	int isRoot, fd = open_path(name, &isRoot);

	if (fd < 0) return fd;
	close(fd);
	return 0;
}

int WindrvFs_GetAttr(const WindrvName* name)
{
	WindrvEntry e;
	int fd = open_entry(name, O_RDONLY, &e);

	if (fd < 0) return fd;
	close(fd);
	return e.attr;
}

static int find_volume(const WindrvName* name, WindrvEntry* out)
{
	int isRoot, fd = open_path(name, &isRoot);

	if (fd < 0) return fd;
	close(fd);
	if (!isRoot) return WFS_FILENOTFND;
	memset(out, 0, sizeof(*out));
	if (WindrvFs_ConvertName(s_label, -1, out->name) < 0)
		strcpy((char*)out->name, "WINDRV");
	out->attr = WFS_ATTR_VOLUME;
	return 0;
}

static int search_add(Search* s, int* cap, const struct stat* st, const uint8_t* name)
{
	if (s->count == *cap) {
		int n = *cap ? *cap * 2 : 32;
		WindrvEntry* v = realloc(s->v, (size_t)n * sizeof(*v));
		if (!v) return 0;
		s->v = v;
		*cap = n;
	}
	fill_entry(st, name, &s->v[s->count++]);
	return 1;
}

// The whole result is taken at the first call, so changes to the folder do not
// disturb a search in progress. The guest's buffer holds the search id and the
// position; copies of the buffer therefore continue independently.
int WindrvFs_FindFirst(const WindrvName* name, uint8_t attr, uint32_t* id, WindrvEntry* out)
{
	Pattern pat;
	HostList list;
	Search found;
	Search* slot = &s_search[0];
	struct stat st;
	int isRoot, i, cap = 0, ok = 1, dir;

	if ((attr & (WFS_ATTR_ARCHIVE | WFS_ATTR_DIRECTORY | WFS_ATTR_VOLUME)) == WFS_ATTR_VOLUME) {
		*id = 0;	// one label, so there is never a next one
		return find_volume(name, out);
	}
	dir = open_path(name, &isRoot);
	if (dir < 0) return dir;
	make_pattern(name, &pat);
	if (!list_dir(dir, &list)) {
		close(dir);
		return WFS_FILENOTFND;
	}
	memset(&found, 0, sizeof(found));
	// A FAT directory holds these two, and file managers use "..".
	if (!isRoot && (attr & WFS_ATTR_DIRECTORY) && fstat(dir, &st) == 0 &&
	    match_part(pat.ext, pat.extLen, (const uint8_t*)"", 0)) {
		for (i = 1; ok && i <= 2; i++) {
			const uint8_t* dots = (const uint8_t*)(i == 1 ? "." : "..");
			if (match_part(pat.stem, pat.stemLen, dots, i)) ok = search_add(&found, &cap, &st, dots);
		}
	}
	for (i = 0; ok && i < list.count; i++) {
		if (!(attr & (list.v[i].isDir ? WFS_ATTR_DIRECTORY : WFS_ATTR_ARCHIVE))) continue;
		if (!match(&pat, list.v[i].human)) continue;
		if (fstatat(dir, list.v[i].host, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
		if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) continue;
		ok = search_add(&found, &cap, &st, list.v[i].human);
	}
	list_free(&list);
	close(dir);
	if (!ok || found.count == 0) {
		free(found.v);
		return ok ? WFS_FILENOTFND : WFS_OUTOFMEM;
	}
	*out = found.v[0];
	*id = 0;
	if (found.count == 1) {
		free(found.v);
		return 0;
	}
	// Take a free slot or drop the oldest search. Guests may stop halfway.
	for (i = 0; i < SEARCH_MAX; i++) {
		if (s_search[i].id < slot->id) slot = &s_search[i];
	}
	search_free(slot);
	found.id = s_nextSearch++;
	if (s_nextSearch == 0) s_nextSearch = 1;
	*slot = found;
	*id = found.id;
	return 0;
}

int WindrvFs_FindNext(uint32_t id, uint16_t* index, WindrvEntry* out)
{
	int i;

	if (s_root < 0) return WFS_FATAL_MEDIAOFFLINE;
	for (i = 0; id && i < SEARCH_MAX; i++) {
		if (s_search[i].id != id) continue;
		if (*index + 1 >= s_search[i].count) break;
		++*index;
		*out = s_search[i].v[*index];
		return 0;
	}
	return WFS_LASTFILE;
}

static OpenFile* file_find(uint32_t key)
{
	int i;
	for (i = 0; key && i < FILE_MAX; i++) {
		if (s_file[i].key == key) return &s_file[i];
	}
	return NULL;
}

static OpenFile* file_free(void)
{
	int i;
	for (i = 0; i < FILE_MAX; i++) {
		if (!s_file[i].key) return &s_file[i];
	}
	return NULL;
}

int WindrvFs_Open(uint32_t key, const WindrvName* name, int forWriting, WindrvEntry* out)
{
	OpenFile* f;
	int fd;

	if (key == 0) return WFS_INVALIDPRM;
	if (forWriting && (fd = check_writable()) != 0) return fd;
	// The guest reuses an FCB only once it is done with the file it held.
	WindrvFs_Close(key);
	fd = open_entry(name, forWriting ? O_RDWR : O_RDONLY, out);
	if (fd < 0) return fd;
	// An ACL can allow writing to a file whose mode says read-only.
	if ((out->attr & WFS_ATTR_DIRECTORY) || (forWriting && (out->attr & WFS_ATTR_READONLY))) {
		close(fd);
		return WFS_CANTACCESS;
	}
	f = file_free();
	if (!f) {
		close(fd);
		return WFS_OVEROPENED;
	}
	f->key = key;
	f->fd = fd;
	return 0;
}

int WindrvFs_Close(uint32_t key)
{
	OpenFile* f = file_find(key);

	if (!f) return WFS_NOTOPENED;
	close(f->fd);
	f->key = 0;
	return 0;
}

int WindrvFs_Read(uint32_t key, uint32_t pos, uint8_t* buf, uint32_t size)
{
	OpenFile* f = file_find(key);
	ssize_t n;

	if (!f) return WFS_NOTOPENED;
	// The guest is told of no more than this, see fill_entry.
	if (pos >= 0x7fffffff) return 0;
	if (size > 0x7fffffff - pos) size = 0x7fffffff - pos;
	do {
		n = pread(f->fd, buf, size, (off_t)pos);
	} while (n < 0 && errno == EINTR);
	return n < 0 ? WFS_INVALIDFUNC : (int)n;
}

int WindrvFs_Size(uint32_t key)
{
	OpenFile* f = file_find(key);
	struct stat st;

	if (!f) return WFS_NOTOPENED;
	if (fstat(f->fd, &st) != 0) return WFS_INVALIDFUNC;
	return st.st_size > 0x7fffffff ? 0x7fffffff : (int)st.st_size;
}

// -----------------------------------------------------------------------
//   Changes
// -----------------------------------------------------------------------

// Error of a failed call that would have added something
static int add_error(int other)
{
	return errno == ENOSPC || errno == EDQUOT ? WFS_DISKFULL : other;
}

static int utf8_encode(uint32_t cp, char* out)
{
	if (cp < 0x80) { out[0] = (char)cp; return 1; }
	if (cp < 0x800) {
		out[0] = (char)(0xc0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3f));
		return 2;
	}
	out[0] = (char)(0xe0 | (cp >> 12));
	out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
	out[2] = (char)(0x80 | (cp & 0x3f));
	return 3;
}

// Converts Shift-JIS to UTF-8. Returns the length, or -1.
static int to_host(const uint8_t* s, int len, char* out)
{
	static iconv_t cd = (iconv_t)-1;
	int i, n = 0;

	for (i = 0; i < len; ) {
		if (s[i] < 0x80) {
			out[n++] = (char)s[i++];
		} else if (s[i] >= 0xa1 && s[i] <= 0xdf) {
			n += utf8_encode(0xff61u + s[i++] - 0xa1u, out + n);
		} else {
			char *pi = (char*)s + i, *po = out + n;
			size_t ni = 2, no = 4;

			if (!sjis_lead(s[i]) || i + 1 >= len) return -1;
			if (cd == (iconv_t)-1) {
				cd = iconv_open("UTF-8", "CP932");
				if (cd == (iconv_t)-1) return -1;
			}
			iconv(cd, NULL, NULL, NULL, NULL);
			if (iconv(cd, &pi, &ni, &po, &no) != 0 || ni != 0) return -1;
			n = (int)(po - out);
			i += 2;
		}
	}
	return n;
}

#define HOST_NAME_SIZE (WFS_NAME_SIZE * 3 + 4)

// Host name for something new in a directory where nothing has the name yet.
// Returns 0 if there is none that would be listed under the name given.
static int new_name(int dir, const WindrvName* name, char host[HOST_NAME_SIZE])
{
	Pattern pat;
	uint8_t want[WFS_NAME_SIZE], back[WFS_NAME_SIZE];
	int n;

	make_pattern(name, &pat);
	if (pat.stemLen == 0) return 0;
	// make_pattern folds; the case the guest gave is kept
	memcpy(want, name->name, 8);
	if (pat.stemLen > 8) memcpy(want + 8, name->add, (size_t)pat.stemLen - 8);
	n = pat.stemLen;
	if (pat.extLen) {
		want[n++] = '.';
		memcpy(want + n, name->ext, (size_t)pat.extLen);
		n += pat.extLen;
	} else if (memchr(want, '.', (size_t)n)) {
		return 0;	// would be split differently
	}
	want[n] = '\0';
	if (memchr(want, 0, (size_t)n)) return 0;
	n = to_host(want, n, host);
	if (n < 0) return 0;
	host[n] = '\0';
	if (WindrvFs_ConvertName(host, -1, back) != 1 || strcmp((char*)back, (char*)want) != 0) return 0;
	aliases_release(dir, back);
	return 1;
}

// The directory of a request, its contents, and the entry the request names
typedef struct {
	int dir;
	HostList list;
	int index;		// -1: no such entry
	struct stat st;		// of the entry
} Target;

static void target_free(Target* t)
{
	list_free(&t->list);
	close(t->dir);
}

static int target_find(const WindrvName* name, Target* t)
{
	Pattern pat;
	int isRoot;

	t->dir = open_path(name, &isRoot);
	if (t->dir < 0) return t->dir;
	make_pattern(name, &pat);
	if (pat.stemLen == 0 || has_wildcard(&pat) || !list_dir(t->dir, &t->list)) {
		close(t->dir);
		return WFS_INVALIDPATH;
	}
	t->index = find_entry(&t->list, &pat);
	if (t->index >= 0 && fstatat(t->dir, t->list.v[t->index].host, &t->st, AT_SYMLINK_NOFOLLOW) != 0)
		t->index = -1;
	return 0;
}

int WindrvFs_Create(uint32_t key, const WindrvName* name, uint8_t attr, int overwrite, WindrvEntry* out)
{
	Target t;
	OpenFile* f;
	struct stat st;
	char host[HOST_NAME_SIZE];
	uint8_t human[WFS_NAME_SIZE];
	int fd, r = check_writable();

	if (r) return r;
	if (key == 0) return WFS_INVALIDPRM;
	if (attr & (WFS_ATTR_DIRECTORY | WFS_ATTR_VOLUME)) return WFS_CANTACCESS;
	WindrvFs_Close(key);
	f = file_free();	// before anything is emptied
	if (!f) return WFS_OVEROPENED;
	r = target_find(name, &t);
	if (r) return r;

	if (t.index >= 0) {
		if (!overwrite) r = WFS_FILEEXIST;
		else if (!S_ISREG(t.st.st_mode) || !(t.st.st_mode & S_IWUSR)) r = WFS_CANTACCESS;
		if (r) {
			target_free(&t);
			return r;
		}
		memcpy(human, t.list.v[t.index].human, sizeof(human));
		fd = openat(t.dir, t.list.v[t.index].host, O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	} else {
		if (!new_name(t.dir, name, host)) {
			target_free(&t);
			return WFS_INVALIDPATH;
		}
		WindrvFs_ConvertName(host, -1, human);
		// O_EXCL: something hidden from the guest may have the name
		fd = openat(t.dir, host, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
	}
	if (fd < 0) {
		r = add_error(WFS_CANTACCESS);
	// The attribute comes first: if it fails, nothing has been emptied.
	} else if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
	           ((attr & WFS_ATTR_READONLY) && fchmod(fd, st.st_mode & 0555) != 0) ||
	           (st.st_size && ftruncate(fd, 0) != 0) || fstat(fd, &st) != 0) {
		close(fd);
		if (t.index < 0) unlinkat(t.dir, host, 0);
		r = WFS_CANTACCESS;
	}
	target_free(&t);
	if (r) return r;
	fill_entry(&st, human, out);
	f->key = key;
	f->fd = fd;
	return 0;
}

int WindrvFs_Write(uint32_t key, uint32_t pos, const uint8_t* buf, uint32_t size)
{
	OpenFile* f = file_find(key);
	uint32_t done = 0;
	int r = check_writable();

	if (r) return r;
	if (!f) return WFS_NOTOPENED;
	// Human68k's sizes and results are signed
	if (pos > 0x7fffffff) return WFS_CANTSEEK;
	if (size > 0x7fffffff - pos) size = 0x7fffffff - pos;
	while (done < size) {
		ssize_t n = pwrite(f->fd, buf + done, size - done, (off_t)pos + done);
		if (n > 0) {
			done += (uint32_t)n;
		} else if (n == 0 || errno != EINTR) {
			if (n < 0 && !done && errno != ENOSPC && errno != EDQUOT) return WFS_CANTWRITE;
			break;
		}
	}
	return (int)done;
}

int WindrvFs_Truncate(uint32_t key, uint32_t size)
{
	OpenFile* f = file_find(key);
	int r = check_writable();

	if (r) return r;
	if (!f) return WFS_NOTOPENED;
	if (size > 0x7fffffff) return WFS_CANTSEEK;
	return ftruncate(f->fd, (off_t)size) == 0 ? 0 : add_error(WFS_CANTWRITE);
}

int WindrvFs_SetTime(uint32_t key, uint16_t date, uint16_t time)
{
	OpenFile* f = file_find(key);
	struct timespec ts[2];
	struct tm tm;
	int r = check_writable();

	if (r) return r;
	if (!f) return WFS_NOTOPENED;
	memset(&tm, 0, sizeof(tm));
	tm.tm_year = (date >> 9) + 80;
	tm.tm_mon = ((date >> 5) & 15) - 1;
	tm.tm_mday = date & 31;
	tm.tm_hour = time >> 11;
	tm.tm_min = (time >> 5) & 63;
	tm.tm_sec = (time & 31) * 2;
	tm.tm_isdst = -1;
	if (tm.tm_mon < 0 || tm.tm_mon > 11 || tm.tm_mday < 1 ||
	    tm.tm_hour > 23 || tm.tm_min > 59 || tm.tm_sec > 59) return WFS_INVALIDPRM;
	memset(ts, 0, sizeof(ts));
	ts[0].tv_nsec = UTIME_OMIT;
	ts[1].tv_sec = mktime(&tm);
	return futimens(f->fd, ts) == 0 ? 0 : WFS_CANTWRITE;
}

int WindrvFs_MakeDir(const WindrvName* name)
{
	Target t;
	char host[HOST_NAME_SIZE];
	int r = check_writable();

	if (!r) r = target_find(name, &t);
	if (r) return r;
	if (t.index >= 0) r = WFS_DIRALREADY;
	else if (!new_name(t.dir, name, host)) r = WFS_INVALIDPATH;
	else if (mkdirat(t.dir, host, 0777) != 0)
		r = errno == EEXIST ? WFS_DIRALREADY : add_error(WFS_CANTACCESS);
	target_free(&t);
	return r;
}

// Finder leaves .DS_Store in folders it has shown. The guest cannot see it, so
// a directory holding nothing else counts as empty.
static void remove_finder_file(int dir, const char* host)
{
	int fd = openat(dir, host, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	int only = 1;
	DIR* d;
	struct dirent* e;

	if (fd < 0) return;
	d = fdopendir(fd);
	if (!d) {
		close(fd);
		return;
	}
	while ((e = readdir(d)) != NULL) {
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") &&
		    strcmp(e->d_name, ".DS_Store") && strcmp(e->d_name, "._.DS_Store")) only = 0;
	}
	if (only) {
		unlinkat(dirfd(d), ".DS_Store", 0);
		unlinkat(dirfd(d), "._.DS_Store", 0);	// its attributes, on FAT
	}
	closedir(d);
}

int WindrvFs_RemoveDir(const WindrvName* name)
{
	Target t;
	int r = check_writable();

	if (!r) r = target_find(name, &t);
	if (r) return r;
	if (t.index < 0 || !S_ISDIR(t.st.st_mode)) {
		r = WFS_DIRNOTFND;
	} else if (!(t.st.st_mode & S_IWUSR)) {
		r = WFS_CANTDELETE;
	} else {
		const char* host = t.list.v[t.index].host;
		if (unlinkat(t.dir, host, AT_REMOVEDIR) != 0) {
			remove_finder_file(t.dir, host);
			if (unlinkat(t.dir, host, AT_REMOVEDIR) != 0) r = WFS_CANTDELETE;
		}
	}
	target_free(&t);
	return r;
}

int WindrvFs_Delete(const WindrvName* name)
{
	Target t;
	int r = check_writable();

	if (!r) r = target_find(name, &t);
	if (r) return r;
	if (t.index < 0) r = WFS_FILENOTFND;
	// The host would delete a read-only file; Human68k does not.
	else if (!S_ISREG(t.st.st_mode) || !(t.st.st_mode & S_IWUSR) ||
	         unlinkat(t.dir, t.list.v[t.index].host, 0) != 0) r = WFS_CANTDELETE;
	target_free(&t);
	return r;
}

// For file systems without an exclusive rename (FAT, exFAT, some servers):
// claims the name with an empty entry, which fails if there is one, and
// replaces that. Nobody else can create the name in between.
static int rename_claimed(int fromDir, const char* from, int toDir, const char* to, int isDir)
{
	int e;

	if (isDir) {
		if (mkdirat(toDir, to, 0777) != 0) return -1;
	} else {
		int fd = openat(toDir, to, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
		if (fd < 0) return -1;
		close(fd);
	}
	if (renameat(fromDir, from, toDir, to) == 0) return 0;
	e = errno;
	unlinkat(toDir, to, isDir ? AT_REMOVEDIR : 0);
	errno = e;
	return -1;
}

// Renames without replacing anything, even something that appears meanwhile.
// sameEntry: only the case changes, so the new name finds the entry itself.
static int rename_exclusive(int fromDir, const char* from, int toDir, const char* to, int isDir, int sameEntry)
{
	char temp[40];

#if defined(__APPLE__)
	if (renameatx_np(fromDir, from, toDir, to, RENAME_EXCL) == 0) return 0;
	if (errno != ENOTSUP) return -1;
#elif defined(RENAME_NOREPLACE)
	if (renameat2(fromDir, from, toDir, to, RENAME_NOREPLACE) == 0) return 0;
	if (errno != EINVAL && errno != ENOSYS) return -1;
#endif
	if (!sameEntry) return rename_claimed(fromDir, from, toDir, to, isDir);
	snprintf(temp, sizeof(temp), ".mpx68k-rename-%ld", (long)getpid());
	if (rename_claimed(fromDir, from, toDir, temp, isDir) != 0) return -1;
	if (rename_claimed(toDir, temp, toDir, to, isDir) == 0) return 0;
	rename_claimed(toDir, temp, fromDir, from, isDir);
	errno = EEXIST;
	return -1;
}

int WindrvFs_Rename(const WindrvName* from, const WindrvName* to)
{
	Target a, b;
	struct stat st;
	int same;
	char host[HOST_NAME_SIZE];
	int r = check_writable();

	if (!r) r = target_find(from, &a);
	if (r) return r;
	r = target_find(to, &b);
	if (r) {
		target_free(&a);
		return r;
	}
	if (a.index < 0) {
		r = WFS_FILENOTFND;
	} else if (!(a.st.st_mode & S_IWUSR)) {
		r = WFS_CANTRENAME;
	} else if (b.index >= 0 && (b.st.st_dev != a.st.st_dev || b.st.st_ino != a.st.st_ino)) {
		r = WFS_CANTRENAME;
	} else if (!new_name(b.dir, to, host)) {
		r = WFS_INVALIDPATH;
	} else {
		// The name may belong to something hidden, or, when only the case
		// changes, to the entry itself.
		const char* old = a.list.v[a.index].host;
		same = fstatat(b.dir, host, &st, AT_SYMLINK_NOFOLLOW) == 0;
		if (same && (st.st_dev != a.st.st_dev || st.st_ino != a.st.st_ino))
			r = WFS_CANTRENAME;
		else if (same && b.index >= 0 && strcmp(old, host) == 0)
			r = 0;	// it has that name
		else if (rename_exclusive(a.dir, old, b.dir, host, S_ISDIR(a.st.st_mode), same) != 0)
			r = add_error(WFS_CANTRENAME);
	}
	target_free(&a);
	target_free(&b);
	return r;
}

int WindrvFs_SetAttr(const WindrvName* name, uint8_t attr)
{
	WindrvEntry e;
	struct stat st;
	int fd, r = check_writable();

	if (r) return r;
	if (attr & WFS_ATTR_VOLUME) return WFS_CANTACCESS;
	fd = open_entry(name, O_RDONLY, &e);
	if (fd < 0) return fd;
	r = e.attr;
	// Without write permission a host directory could not be added to
	if (!(e.attr & WFS_ATTR_DIRECTORY) && ((e.attr ^ attr) & WFS_ATTR_READONLY)) {
		if (fstat(fd, &st) != 0 ||
		    fchmod(fd, (attr & WFS_ATTR_READONLY) ? st.st_mode & 0555 : (st.st_mode & 0777) | S_IWUSR) != 0 ||
		    fstat(fd, &st) != 0) {
			r = WFS_CANTACCESS;
		} else {	// FAT volumes accept this and change nothing
			WindrvEntry now;
			fill_entry(&st, e.name, &now);
			r = now.attr;
		}
	}
	close(fd);
	return r;
}
