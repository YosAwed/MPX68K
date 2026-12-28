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
    return WindrvFs_Open(key, &n, &e);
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
    CHECK(WindrvFs_Open(0x1000, &n, &e) == 0 && e.size == 13 && e.attr == 0x20 && e.date != 0, "file: open");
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

int main(void)
{
    char cmd[600];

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
    WindrvFs_ClearRoot();
    CHECK(!WindrvFs_HasRoot() && WindrvFs_Size(0x1000) == WFS_NOTOPENED, "stop sharing");

    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_base);
    if (system(cmd) != 0) printf("could not remove %s\n", g_base);
    printf("%s\n", failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
