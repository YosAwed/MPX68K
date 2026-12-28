// ---------------------------------------------------------------------------------------
//  WINDRV_FS.C - host folder seen as a Human68k remote drive (read-only)
//
//  The guest can only reach what listing the shared folder turns up. A path is
//  followed one directory at a time: each directory is listed, its names are
//  converted to Human68k names, and the entry whose converted name matches is
//  opened relative to the directory. The guest's string is never handed to the
//  host, "." and ".." are not in the listings, and symbolic links are neither
//  listed nor followed, so there is no way out of the folder.
//
//  Names starting with '.' (.DS_Store and the like) are not listed either.
// ---------------------------------------------------------------------------------------

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "windrv_fs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <iconv.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
static char s_label[256];
static Search s_search[SEARCH_MAX];
static uint32_t s_nextSearch = 1;
static OpenFile s_file[FILE_MAX];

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

// Set of names taken in one directory: open addressing, entries are index + 1
typedef struct {
	int* slot;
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

// Takes v[index].human. Returns 0 if another entry has it.
static int name_take(NameSet* set, const HostName* v, int index)
{
	uint32_t h = name_hash(v[index].human) & set->mask;

	while (set->slot[h]) {
		if (same_name(v[set->slot[h] - 1].human, v[index].human)) return 0;
		h = (h + 1) & set->mask;
	}
	set->slot[h] = index + 1;
	return 1;
}

// Gives every entry a name of its own. Names that needed no change go first,
// so a shortened name never takes the place of a real one; the list is sorted,
// so the outcome depends on the directory's contents alone.
static int assign_names(HostList* list)
{
	NameSet set;
	uint8_t* done;
	uint32_t size = 16;
	int i, k, kept = 0;

	while (size < (uint32_t)list->count * 2) size *= 2;
	set.slot = calloc(size, sizeof(int));
	set.mask = size - 1;
	done = calloc((size_t)list->count + 1, 1);
	if (!set.slot || !done) {
		free(set.slot);
		free(done);
		return 0;
	}
	for (i = 0; i < list->count; i++) {
		if (WindrvFs_ConvertName(list->v[i].host, -1, list->v[i].human) == 1)
			done[i] = (uint8_t)name_take(&set, list->v, i);
	}
	for (i = 0; i < list->count; i++) {
		for (k = -1; !done[i] && k < SUFFIX_MAX; k++) {
			if (WindrvFs_ConvertName(list->v[i].host, k, list->v[i].human) < 0) break;
			done[i] = (uint8_t)name_take(&set, list->v, i);
		}
	}
	for (i = 0; i < list->count; i++) {
		if (done[i]) list->v[kept++] = list->v[i];
		else free(list->v[i].host);
	}
	list->count = kept;
	free(set.slot);
	free(done);
	return 1;
}

// Lists the files and directories in an open directory.
static int list_dir(int dirfd, HostList* list)
{
	int cap = 0, ok = 1;
	int fd = openat(dirfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	DIR* d;
	struct dirent* e;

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
		ok = assign_names(list);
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

// Finds the one entry a request names and opens it. Returns a descriptor.
static int open_entry(const WindrvName* name, WindrvEntry* out)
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
	for (i = 0; i < list.count; i++) {
		if (!match(&pat, list.v[i].human)) continue;
		// O_NONBLOCK: it may have become a FIFO since it was listed
		fd = openat(dir, list.v[i].host, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) {
			fd = errno == ENOENT ? WFS_FILENOTFND : WFS_CANTACCESS;
		} else if (fstat(fd, &st) != 0 || !(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))) {
			close(fd);
			fd = WFS_CANTACCESS;
		} else {
			fill_entry(&st, list.v[i].human, out);
		}
		break;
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
}

int WindrvFs_HasRoot(void)
{
	return s_root >= 0;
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
	int fd = open_entry(name, &e);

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

int WindrvFs_Open(uint32_t key, const WindrvName* name, WindrvEntry* out)
{
	OpenFile* f;
	int i, fd;

	if (key == 0) return WFS_INVALIDPRM;
	// The guest reuses an FCB only once it is done with the file it held.
	WindrvFs_Close(key);
	fd = open_entry(name, out);
	if (fd < 0) return fd;
	if (out->attr & WFS_ATTR_DIRECTORY) {
		close(fd);
		return WFS_CANTACCESS;
	}
	for (f = NULL, i = 0; i < FILE_MAX && !f; i++) {
		if (!s_file[i].key) f = &s_file[i];
	}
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
