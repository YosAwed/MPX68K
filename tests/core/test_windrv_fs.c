/*
 * Host folder side of the Windrv device (windrv_fs.c): name conversion,
 * listings and searches, reading, and that nothing outside the shared folder
 * can be reached. Works on a scratch directory it creates and removes.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "windrv_fs.h"

static int failures = 0;

#define CHECK(cond, name) do { \
    if (cond) { \
        printf("PASS: %s\n", name); \
    } else { \
        printf("FAIL: %s (%s:%d)\n", name, __FILE__, __LINE__); \
        failures++; \
    } \
} while (0)

static char g_base[512];
static char g_path[1024];

static const char *at(const char *rel)
{
    snprintf(g_path, sizeof(g_path), "%s/%s", g_base, rel);
    return g_path;
}

static void put(const char *rel, const char *text)
{
    FILE *f = fopen(at(rel), "wb");
    if (!f) { perror(g_path); exit(1); }
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}

/* Builds what DOS _NAMESTS would: dir uses '\', file is "stem.ext". */
static WindrvName name(const char *dir, const char *file)
{
    WindrvName n;
    const char *dot = strrchr(file, '.');
    size_t len = dot ? (size_t)(dot - file) : strlen(file), i;

    memset(&n, 0, sizeof(n));
    memset(n.name, ' ', sizeof(n.name));
    memset(n.ext, ' ', sizeof(n.ext));
    for (i = 0; dir[i] && i < sizeof(n.path); i++) n.path[i] = dir[i] == '\\' ? 0x09 : (uint8_t)dir[i];
    for (i = 0; i < len && i < 18; i++) {
        if (i < 8) n.name[i] = (uint8_t)file[i];
        else n.add[i - 8] = (uint8_t)file[i];
    }
    for (i = 0; dot && dot[1 + i] && i < 3; i++) n.ext[i] = (uint8_t)dot[1 + i];
    return n;
}

static int conv(const char *host, int suffix, const char *want)
{
    uint8_t out[WFS_NAME_SIZE];
    int r = WindrvFs_ConvertName(host, suffix, out);
    if (strcmp((char *)out, want) != 0) {
        size_t i;
        printf("  \"%s\" -> ", host);
        for (i = 0; out[i]; i++) printf("%02x ", out[i]);
        printf("\n");
        return -9;
    }
    return r;
}

/* Runs a whole search; names joined with '|'. */
static char g_found[8192];
static int search(const char *dir, const char *file, uint8_t attr)
{
    WindrvName n = name(dir, file);
    WindrvEntry e;
    uint32_t id;
    uint16_t index = 0;
    int r = WindrvFs_FindFirst(&n, attr, &id, &e), count = 0;

    g_found[0] = '\0';
    if (r < 0) return r;
    do {
        if (count++) strcat(g_found, "|");
        strcat(g_found, (char *)e.name);
    } while (WindrvFs_FindNext(id, &index, &e) == 0);
    return count;
}

static int has(const char *want)
{
    char hay[8300], needle[64];
    snprintf(hay, sizeof(hay), "|%s|", g_found);
    snprintf(needle, sizeof(needle), "|%s|", want);
    return strstr(hay, needle) != NULL;
}

static int open_as(uint32_t key, const char *dir, const char *file)
{
    WindrvName n = name(dir, file);
    WindrvEntry e;
    return WindrvFs_Open(key, &n, 0, &e);
}

static void test_names(void)
{
    CHECK(conv("README.DOC", -1, "README.DOC") == 1, "name: plain 8.3");
    CHECK(conv("eighteen_chars_abc.x", -1, "eighteen_chars_abc.x") == 1, "name: 18 character stem");
    CHECK(conv("nineteen_chars_abcd.x", -1, "nineteen_chars_abc.x") == 0, "name: longer stem is cut");
    CHECK(conv("nineteen_chars_abcd.x", 0, "nineteen_chars_a@0.x") == 0, "name: suffix fits in 18");
    CHECK(conv("nineteen_chars_abcd.x", 37, "nineteen_chars_@11.x") == 0, "name: two digit suffix");
    CHECK(conv("index.html", -1, "index.htm") == 0, "name: extension is cut to 3");
    CHECK(conv("a b:c.txt", -1, "a_b_c.txt") == 0, "name: characters DOS cannot take");
    CHECK(conv("-x", -1, "_x") == 0, "name: leading hyphen");
    CHECK(conv("end.", -1, "end") == 0, "name: trailing period");
    /* テスト.txt */
    CHECK(conv("\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88.txt", -1, "\x83\x65\x83\x58\x83\x67.txt") == 1, "name: kanji code");
    /* ガ and パ in one piece and decomposed, as macOS may store them */
    CHECK(conv("\xe3\x82\xac\xe3\x83\x91", -1, "\x83\x4b\x83\x70") == 1, "name: composed kana");
    CHECK(conv("\xe3\x82\xab\xe3\x82\x99\xe3\x83\x8f\xe3\x82\x9a", -1, "\x83\x4b\x83\x70") == 1, "name: decomposed kana");
    CHECK(conv("\xe3\x81\x8b\xe3\x82\x99\xe3\x81\xaf\xe3\x82\x9a", -1, "\x82\xaa\x82\xcf") == 1, "name: decomposed hiragana");
    CHECK(conv("\xe3\x80\x9c\xef\xbd\x9e", -1, "\x81\x60\x81\x60") == 1, "name: both wave dashes");
    CHECK(conv("\xf0\x9f\x98\x80z", -1, "_z") == 0, "name: emoji");
    CHECK(conv("\xff\xfe", -1, "__") == 0, "name: malformed UTF-8");
    /* 9 kanji are 18 bytes; a tenth, or a suffix, must not split one */
    CHECK(conv("\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c", -1,
               "\x88\x9f\x88\x9f\x88\x9f\x88\x9f\x88\x9f\x88\x9f\x88\x9f\x88\x9f\x88\x9f") == 0, "name: 18 bytes of kanji");
    CHECK(conv("a\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c\xe4\xba\x9c", -1,
               "a\x88\x9f\x88\x9f\x88\x9f\x88\x9f\x88\x9f\x88\x9f\x88\x9f\x88\x9f") == 0, "name: a kanji is never split");
}

static void test_search(void)
{
    WindrvName n;
    WindrvEntry e, e2;
    uint32_t id = 0, id2 = 0;
    uint16_t i1 = 0, i2 = 0;
    int k, r;

    CHECK(search("\\", "????????.???", 0x20) == 5, "search: all files in the root");
    printf("  %s\n", g_found);
    CHECK(has("HELLO.TXT") && has("same_long_name_num.txt") && has("same_long_name_n@0.txt"),
          "search: colliding long names get a suffix");
    CHECK(!has("SUB") && !has("LINK.TXT"), "search: no directories, no symbolic links");
    CHECK(search("\\", "????????.???", 0x10) == 1 && has("SUB"), "search: directories only");
    CHECK(search("\\SUB\\", "????????.???", 0x30) == 4 && has(".") && has("..") && has("INNER.TXT"),
          "search: a subdirectory also has . and ..");
    CHECK(search("\\", "????????.TXT", 0x20) == 4 && !has("NOEXT"), "search: by extension");
    CHECK(search("\\", "hello.txt", 0x20) == 1 && has("HELLO.TXT"), "search: case does not matter");
    CHECK(search("\\", "H????.TXT", 0x20) == 1, "search: ? in the middle");
    CHECK(search("\\", "nothere.txt", 0x20) == WFS_FILENOTFND, "search: no match");
    CHECK(search("\\NODIR\\", "????????.???", 0x20) == WFS_DIRNOTFND, "search: no such directory");
    CHECK(search("\\", "????????.???", 0x08) == 1 && !strncmp(g_found, "windrv", 6), "search: volume label");
    CHECK(search("\\SUB\\", "????????.???", 0x08) == WFS_FILENOTFND, "search: label only in the root");

    n = name("\\", "????????.???");
    r = WindrvFs_FindFirst(&n, 0x20, &id, &e);
    CHECK(r == 0 && WindrvFs_FindFirst(&n, 0x20, &id2, &e2) == 0 && id != id2, "search: two at a time");
    WindrvFs_FindNext(id, &i1, &e);
    WindrvFs_FindNext(id, &i1, &e);
    WindrvFs_FindNext(id2, &i2, &e2);
    CHECK(i1 == 2 && i2 == 1 && strcmp((char *)e.name, (char *)e2.name) != 0, "search: positions are independent");
    for (k = 0; k < 100; k++) WindrvFs_FindFirst(&n, 0x20, &id2, &e2);
    CHECK(WindrvFs_FindNext(id, &i1, &e) == WFS_LASTFILE, "search: an abandoned one is dropped in the end");
    i2 = 0;
    CHECK(WindrvFs_FindNext(id2, &i2, &e2) == 0, "search: the latest one is kept");
}

static void test_files(void)
{
    WindrvName n = name("\\", "HELLO.TXT");
    WindrvEntry e;
    uint8_t buf[64];
    int k, r;

    memset(&e, 0, sizeof(e));
    CHECK(WindrvFs_Open(0x1000, &n, 0, &e) == 0 && e.size == 13 && e.attr == 0x20 && e.date != 0, "file: open");
    CHECK(WindrvFs_Size(0x1000) == 13, "file: size");
    CHECK(WindrvFs_Read(0x1000, 7, buf, sizeof(buf)) == 6 && !memcmp(buf, "world!", 6), "file: read from a position");
    CHECK(WindrvFs_Read(0x1000, 13, buf, sizeof(buf)) == 0, "file: end of file");
    CHECK(WindrvFs_Close(0x1000) == 0 && WindrvFs_Close(0x1000) == WFS_NOTOPENED, "file: close once");
    CHECK(WindrvFs_Read(0x1000, 0, buf, 1) == WFS_NOTOPENED, "file: read after close");
    CHECK(open_as(0x1000, "\\SUB\\", "inner.txt") == 0, "file: in a subdirectory");
    CHECK(open_as(0x1000, "\\", "hello.txt") == 0 && WindrvFs_Size(0x1000) == 13, "file: an FCB used again");
    CHECK(open_as(0x1001, "\\", "SUB") == WFS_CANTACCESS, "file: a directory does not open");
    CHECK(open_as(0x1001, "\\", "????????.???") == WFS_FILENOTFND, "file: a wildcard does not open");
    for (k = 0, r = 0; k < 200 && r == 0; k++) r = open_as(0x2000 + (uint32_t)k, "\\", "HELLO.TXT");
    CHECK(r == WFS_OVEROPENED, "file: too many open");
    WindrvFs_Reset();
    CHECK(WindrvFs_Size(0x1000) == WFS_NOTOPENED && open_as(0x1000, "\\", "HELLO.TXT") == 0, "file: reset closes all");
    n = name("\\", "SUB");
    CHECK(WindrvFs_GetAttr(&n) == 0x10, "attribute: directory");
    chmod(at("windrv_share/HELLO.TXT"), 0444);
    n = name("\\", "HELLO.TXT");
    CHECK(WindrvFs_GetAttr(&n) == 0x21, "attribute: read-only file");
}

static void test_confinement(void)
{
    WindrvName n;

    n = name("\\..\\", "SECRET.TXT");
    CHECK(WindrvFs_CheckDir(&n) == WFS_DIRNOTFND, "outside: \\..\\");
    CHECK(open_as(1, "\\..\\", "SECRET.TXT") == WFS_DIRNOTFND, "outside: \\..\\SECRET.TXT");
    CHECK(open_as(1, "\\SUB\\..\\..\\", "SECRET.TXT") == WFS_DIRNOTFND, "outside: through a subdirectory");
    CHECK(open_as(1, "\\", "LINK.TXT") == WFS_FILENOTFND, "outside: link to a file");
    CHECK(open_as(1, "\\DIRLINK\\", "SECRET.TXT") == WFS_DIRNOTFND, "outside: link to a directory");
    CHECK(open_as(1, "\\", "../SECRET.TXT") == WFS_FILENOTFND, "outside: separator in the file name");
    CHECK(open_as(1, "\\", ".hidden") == WFS_FILENOTFND, "dot files are not there");
    memset(&n, 'A', sizeof(n));     /* no terminator anywhere */
    CHECK(WindrvFs_CheckDir(&n) == WFS_DIRNOTFND, "an unterminated path is refused");
    memset(&n, 0x81, sizeof(n));
    CHECK(WindrvFs_CheckDir(&n) == WFS_DIRNOTFND, "a path of lead bytes is refused");
}

/* ---- writing ---- */
static int host_is(const char *rel, const char *want)
{
    char buf[256];
    size_t n;
    FILE *f = fopen(at(rel), "rb");
    if (!f) return 0;
    n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    return n == strlen(want) && !memcmp(buf, want, n);
}
static int exists(const char *rel) { struct stat st; return lstat(at(rel), &st) == 0; }

static int create(const char *dir, const char *file, uint8_t attr, int overwrite, const char *text)
{
    WindrvName n = name(dir, file);
    WindrvEntry e;
    int r = WindrvFs_Create(0x5000, &n, attr, overwrite, &e);
    if (r == 0) {
        r = WindrvFs_Write(0x5000, 0, (const uint8_t *)text, (uint32_t)strlen(text)) == (int)strlen(text) ? 0 : -999;
        WindrvFs_Close(0x5000);
    }
    return r;
}
static int del(const char *dir, const char *file) { WindrvName n = name(dir, file); return WindrvFs_Delete(&n); }
static int md(const char *dir, const char *file) { WindrvName n = name(dir, file); return WindrvFs_MakeDir(&n); }
static int rd(const char *dir, const char *file) { WindrvName n = name(dir, file); return WindrvFs_RemoveDir(&n); }
static int ren(const char *d1, const char *f1, const char *d2, const char *f2)
{
    WindrvName a = name(d1, f1), b = name(d2, f2);
    return WindrvFs_Rename(&a, &b);
}
static int chattr(const char *file, uint8_t attr) { WindrvName n = name("\\", file); return WindrvFs_SetAttr(&n, attr); }

static void test_protected(void)
{
    WindrvName n = name("\\", "NOEXT");
    WindrvEntry e;

    CHECK(create("\\", "NEW.TXT", 0x20, 1, "x") == WFS_FATAL_WRITEPROTECT && del("\\", "NOEXT") == WFS_FATAL_WRITEPROTECT &&
          md("\\", "D") == WFS_FATAL_WRITEPROTECT && rd("\\", "SUB") == WFS_FATAL_WRITEPROTECT &&
          ren("\\", "NOEXT", "\\", "X") == WFS_FATAL_WRITEPROTECT && chattr("NOEXT", 1) == WFS_FATAL_WRITEPROTECT &&
          WindrvFs_Open(1, &n, 1, &e) == WFS_FATAL_WRITEPROTECT, "protected: every change is refused");
    WindrvFs_SetWritable(1);
    CHECK(WindrvFs_Open(1, &n, 1, &e) == 0, "protected: opens once writing is allowed");
    WindrvFs_SetWritable(0);
    CHECK(WindrvFs_Write(1, 0, (const uint8_t *)"y", 1) == WFS_FATAL_WRITEPROTECT &&
          WindrvFs_Truncate(1, 0) == WFS_FATAL_WRITEPROTECT && WindrvFs_SetTime(1, 0x5000, 0) == WFS_FATAL_WRITEPROTECT,
          "protected: also through a file opened before");
    WindrvFs_Close(1);
    CHECK(host_is("windrv_share/NOEXT", "x") && !exists("windrv_share/NEW.TXT"), "protected: nothing changed");
}

static void test_write(void)
{
    WindrvName n;
    WindrvEntry e;
    struct stat st;
    struct tm tm;
    uint8_t buf[8];

    WindrvFs_SetWritable(1);
    CHECK(WindrvFs_IsWritable() && WindrvFs_FreeSpace() > 0, "write: allowed");
    CHECK(create("\\", "New.txt", 0x20, 0, "first") == 0 && host_is("windrv_share/New.txt", "first"), "create: a new file, case kept");
    CHECK(create("\\", "NEW.TXT", 0x20, 0, "2") == WFS_FILEEXIST && host_is("windrv_share/New.txt", "first"), "create: does not replace unless asked");
    CHECK(create("\\", "NEW.TXT", 0x20, 1, "2") == 0 && host_is("windrv_share/New.txt", "2"), "create: replaces the file it matches");
    CHECK(create("\\", "same_long_name_num.txt", 0x20, 1, "L") == 0 && host_is("windrv_share/same_long_name_number_1.txt", "L"),
          "create: a shortened name means the long file");
    CHECK(create("\\", "\x83\x65\x83\x58\x83\x67\xb1.txt", 0x20, 0, "j") == 0 &&
          host_is("windrv_share/\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88\xef\xbd\xb1.txt", "j"), "create: Japanese name");
    CHECK(create("\\SUB\\", "eighteen_chars_abc.xyz", 0x20, 0, "s") == 0 && host_is("windrv_share/SUB/eighteen_chars_abc.xyz", "s"),
          "create: 18 character name in a subdirectory");
    CHECK(create("\\NODIR\\", "A.TXT", 0x20, 0, "s") == WFS_DIRNOTFND, "create: no such directory");
    CHECK(create("\\", "SUB", 0x20, 1, "s") == WFS_CANTACCESS, "create: not over a directory");
    CHECK(create("\\", "A", 0x10, 1, "s") == WFS_CANTACCESS, "create: no directory attribute");
    CHECK(create("\\", "HELLO.TXT", 0x20, 1, "s") == WFS_CANTACCESS && host_is("windrv_share/HELLO.TXT", "Hello, world!"),
          "create: not over a read-only file");
    n = name("\\", "ro.txt");
    CHECK(WindrvFs_Create(7, &n, 0x21, 0, &e) == 0 && e.attr == 0x21 && WindrvFs_Write(7, 0, (const uint8_t *)"ro", 2) == 2,
          "create: a read-only file can be filled");
    WindrvFs_Close(7);
    CHECK(WindrvFs_Open(7, &n, 1, &e) == WFS_CANTACCESS && del("\\", "ro.txt") == WFS_CANTDELETE && ren("\\", "ro.txt", "\\", "rw.txt") == WFS_CANTRENAME,
          "read-only file: no writing, deleting or renaming");
    CHECK(chattr("ro.txt", 0x20) == 0x20 && del("\\", "ro.txt") == 0 && !exists("windrv_share/ro.txt"), "attribute: cleared, then deleted");
    CHECK(chattr("NOEXT", 0x01) == 0x21 && chattr("NOEXT", 0x20) == 0x20 && chattr("SUB", 0x01) == 0x10, "attribute: files only");

    n = name("\\", "new.txt");
    CHECK(WindrvFs_Open(7, &n, 1, &e) == 0 && WindrvFs_Write(7, 1, (const uint8_t *)"345", 3) == 3 &&
          WindrvFs_Read(7, 0, buf, 8) == 4 && !memcmp(buf, "2345", 4), "write: extends, and reads back");
    CHECK(WindrvFs_Truncate(7, 2) == 0 && WindrvFs_Size(7) == 2, "write: truncate");
    CHECK(WindrvFs_SetTime(7, (21 << 9) | (3 << 5) | 4, (5 << 11) | (6 << 5) | 7) == 0, "time: set");
    CHECK(WindrvFs_SetTime(7, 13 << 5 | 1, 0) == WFS_INVALIDPRM, "time: month 13 is refused");
    WindrvFs_Close(7);
    stat(at("windrv_share/New.txt"), &st);
    localtime_r(&st.st_mtime, &tm);
    CHECK(tm.tm_year == 101 && tm.tm_mon == 2 && tm.tm_mday == 4 && tm.tm_hour == 5 && tm.tm_min == 6 && tm.tm_sec == 14, "time: on the host");
    n = name("\\", "new.txt");
    WindrvFs_Open(7, &n, 0, &e);
    CHECK(WindrvFs_Write(7, 0, (const uint8_t *)"z", 1) == WFS_CANTWRITE, "write: not through a file opened for reading");
    WindrvFs_Close(7);

    CHECK(md("\\", "DIR1") == 0 && md("\\", "dir1") == WFS_DIRALREADY && md("\\", "NOEXT") == WFS_DIRALREADY, "directory: made once");
    CHECK(create("\\DIR1\\", "F", 0x20, 0, "f") == 0 && rd("\\", "DIR1") == WFS_CANTDELETE, "directory: not removed with contents");
    CHECK(ren("\\DIR1\\", "F", "\\SUB\\", "G.TXT") == 0 && host_is("windrv_share/SUB/G.TXT", "f"), "rename: to another directory");
    put("windrv_share/DIR1/.DS_Store", "finder");
    put("windrv_share/DIR1/.keep", "k");
    CHECK(rd("\\", "DIR1") == WFS_CANTDELETE && exists("windrv_share/DIR1/.DS_Store"), "directory: hidden files count, and stay");
    unlink(at("windrv_share/DIR1/.keep"));
    CHECK(rd("\\", "DIR1") == 0 && !exists("windrv_share/DIR1"), "directory: Finder's file does not count");
    CHECK(rd("\\", "NOEXT") == WFS_DIRNOTFND && del("\\", "SUB") == WFS_CANTDELETE, "files and directories are not mixed up");
    CHECK(ren("\\", "NEW.TXT", "\\", "NOEXT") == WFS_CANTRENAME && host_is("windrv_share/NOEXT", "x"), "rename: never replaces a file");
    CHECK(ren("\\", "NEW.TXT", "\\", "new.TXT") == 0 && ren("\\", "NEW.TXT", "\\", "B.TXT") == 0 && exists("windrv_share/B.TXT"),
          "rename: case only, then name");
    CHECK(ren("\\", "SUB", "\\SUB\\", "X") == WFS_CANTRENAME && exists("windrv_share/SUB"), "rename: a directory not into itself");
    CHECK(ren("\\", "NONE", "\\", "X") == WFS_FILENOTFND, "rename: nothing there");
    CHECK(del("\\", "B.TXT") == 0 && del("\\", "B.TXT") == WFS_FILENOTFND && del("\\", "????????.???") < 0, "delete: one file, no wildcards");
}

static void test_alias_stability(void)
{
    WindrvEntry e;
    WindrvName n;
    int i, r = 0;
    char file[64];

    md("\\", "ALIAS");
    put("windrv_share/ALIAS/same_long_name_number_1.txt", "1");
    put("windrv_share/ALIAS/same_long_name_number_2.txt", "2");
    put("windrv_share/ALIAS/same_long_name_number_3.txt", "3");
    search("\\ALIAS\\", "????????.???", 0x20);
    CHECK(has("same_long_name_num.txt") && has("same_long_name_n@0.txt") && has("same_long_name_n@1.txt"), "alias: three files");
    CHECK(del("\\ALIAS\\", "same_long_name_num.txt") == 0 && del("\\ALIAS\\", "same_long_name_n@0.txt") == 0 &&
          !exists("windrv_share/ALIAS/same_long_name_number_1.txt") && !exists("windrv_share/ALIAS/same_long_name_number_2.txt") &&
          exists("windrv_share/ALIAS/same_long_name_number_3.txt"), "alias: a deletion does not move names to other files");
    CHECK(del("\\ALIAS\\", "same_long_name_n@0.txt") == WFS_FILENOTFND, "alias: a deleted file's name means nothing");
    put("windrv_share/ALIAS/same_long_name_number_0.txt", "0");
    n = name("\\ALIAS\\", "same_long_name_n@1.txt");
    CHECK(WindrvFs_Open(9, &n, 0, &e) == 0 && WindrvFs_Read(9, 0, (uint8_t *)file, 1) == 1 && file[0] == '3', "alias: nor does a file added on the host");
    WindrvFs_Close(9);
    CHECK(search("\\ALIAS\\", "????????.???", 0x20) == 2 && has("same_long_name_n@2.txt"), "alias: the new file gets an unused name");
    create("\\ALIAS\\", "same_long_name_num.txt", 0x20, 0, "x");
    CHECK(host_is("windrv_share/ALIAS/same_long_name_num.txt", "x") && host_is("windrv_share/ALIAS/same_long_name_number_3.txt", "3"),
          "alias: a freed name can be created anew");
    for (i = 0; i < 1400 && r == 0; i++) {      /* more than there are suffixes */
        snprintf(file, sizeof(file), "windrv_share/ALIAS/another_long_name_%d.dat", i);
        put(file, "x");
        r = search("\\ALIAS\\", "????????.DAT", 0x20) == 1 ? 0 : -1;
        unlink(at(file));
    }
    CHECK(r == 0, "alias: names are reused when they run out");

    /* A host file really called what another file is shown as */
    WindrvFs_Reset();
    put("windrv_share/ALIAS/same_long_name_num.txt", "real");
    search("\\ALIAS\\", "????????.???", 0x20);
    CHECK(has("same_long_name_num.txt") && has("same_long_name_n@0.txt") && has("same_long_name_n@1.txt"), "alias: a real name goes before a shortened one");
    put("windrv_share/ALIAS/same_long_name_n@0.txt", "late");
    CHECK(search("\\ALIAS\\", "????????.???", 0x20) == 4, "alias: all are shown");
    CHECK(del("\\ALIAS\\", "same_long_name_n@0.txt") == 0 && host_is("windrv_share/ALIAS/same_long_name_n@0.txt", "late") &&
          !exists("windrv_share/ALIAS/same_long_name_number_0.txt"), "alias: a real name added later does not take one in use");
    /* A freed name taken by a real file is not claimed back */
    del("\\ALIAS\\", "same_long_name_n@1.txt");
    create("\\ALIAS\\", "same_long_name_n@1.txt", 0x20, 0, "mine");
    put("windrv_share/ALIAS/same_long_name_number_3.txt", "back");
    search("\\ALIAS\\", "????????.???", 0x20);
    CHECK(del("\\ALIAS\\", "same_long_name_n@1.txt") == 0 && !exists("windrv_share/ALIAS/same_long_name_n@1.txt") &&
          host_is("windrv_share/ALIAS/same_long_name_number_3.txt", "back"), "alias: a file that returns leaves the name to its new owner");
}

static void test_big_file(void)
{
    WindrvName n = name("\\", "HUGE.BIN");
    WindrvEntry e;
    uint8_t buf[8];

    put("windrv_share/HUGE.BIN", "x");
    if (truncate(at("windrv_share/HUGE.BIN"), 0x80000010LL) != 0) return;     /* sparse */
    CHECK(WindrvFs_Open(9, &n, 0, &e) == 0 && e.size == 0x7fffffff && WindrvFs_Read(9, 0x7ffffffd, buf, 8) == 2 &&
          WindrvFs_Read(9, 0x7fffffff, buf, 8) == 0, "file: ends where its reported size does");
    WindrvFs_Close(9);
    unlink(at("windrv_share/HUGE.BIN"));
}

static void test_write_confinement(void)
{
    static const char *const bad[] = { "../X", "..", ".", ".hid", "a/b", "a:b", "a b", "-x", "a*b", "a\x01", "\x81", "\x85\x40x" };
    unsigned i;
    int ok = 1;

    for (i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        if (create("\\", bad[i], 0x20, 1, "x") >= 0 || md("\\", bad[i]) >= 0 || ren("\\", "NOEXT", "\\", bad[i]) >= 0) {
            printf("  accepted: %s\n", bad[i]);
            ok = 0;
        }
    }
    CHECK(ok, "outside: names that could not be listed are refused");
    CHECK(create("\\", "LINK.TXT", 0x20, 1, "bad") < 0 && create("\\DIRLINK\\", "SECRET.TXT", 0x20, 1, "bad") < 0 &&
          create("\\..\\", "SECRET.TXT", 0x20, 1, "bad") < 0 && del("\\", "LINK.TXT") < 0 && del("\\..\\", "SECRET.TXT") < 0 &&
          ren("\\", "NOEXT", "\\", "LINK.TXT") == WFS_CANTRENAME && md("\\", "DIRLINK") == WFS_DIRALREADY &&
          ren("\\", "NOEXT", "\\..\\", "OUT") < 0, "outside: links and .. are refused");
    CHECK(host_is("SECRET.TXT", "secret") && !exists("OUT") && exists("windrv_share/LINK.TXT") && host_is("windrv_share/NOEXT", "x"),
          "outside: nothing changed");
    CHECK(WindrvFs_SetRoot(at("windrv_share")) && !WindrvFs_IsWritable(), "a folder shared anew is read-only");
}

/* Not through a shell: TMPDIR may contain anything. */
static void remove_tree(char *dir)
{
    char *const argv[] = { "rm", "-rf", dir, NULL };
    int status = -1;
    pid_t pid = fork();
    if (pid == 0) { execvp("rm", argv); _exit(127); }
    if (pid < 0 || waitpid(pid, &status, 0) != pid || status != 0) printf("could not remove %s\n", dir);
}

int main(void)
{
    snprintf(g_base, sizeof(g_base), "%s/windrvtestXXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(g_base)) { perror("mkdtemp"); return 1; }
    mkdir(at("windrv_share"), 0755);
    mkdir(at("windrv_share/SUB"), 0755);
    put("SECRET.TXT", "secret");
    put("windrv_share/HELLO.TXT", "Hello, world!");
    put("windrv_share/NOEXT", "x");
    put("windrv_share/same_long_name_number_1.txt", "1");
    put("windrv_share/same_long_name_number_2.txt", "2");
    put("windrv_share/twelve_chars.txt", "12");
    put("windrv_share/.hidden", "h");
    put("windrv_share/SUB/INNER.TXT", "inner");
    put("windrv_share/SUB/OTHER.TXT", "other");
    symlink("../SECRET.TXT", at("windrv_share/LINK.TXT"));
    symlink("..", at("windrv_share/DIRLINK"));

    test_names();
    CHECK(search("\\", "????????.???", 0x20) == WFS_FATAL_MEDIAOFFLINE, "no folder: media offline");
    CHECK(!WindrvFs_SetRoot(at("nothere")) && !WindrvFs_HasRoot(), "a missing folder is refused");
    CHECK(WindrvFs_SetRoot(at("windrv_share/")) && WindrvFs_HasRoot(), "share a folder");
    test_search();
    test_files();
    test_confinement();
    test_protected();
    test_write();
    test_alias_stability();
    test_big_file();
    test_write_confinement();
    WindrvFs_ClearRoot();
    CHECK(!WindrvFs_HasRoot() && WindrvFs_Size(0x1000) == WFS_NOTOPENED, "stop sharing");

    remove_tree(g_base);
    printf("%s\n", failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
