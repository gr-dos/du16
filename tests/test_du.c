/*
 * Host-side tests for du.c, against a mock disk: the DOS calls of
 * struct du_ops answered from a table of files, with DOS's rules for
 * attributes, "." and "..", and errors.
 */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "du.h"
#include "unit.h"

/* ------------------------------------------------------------------ */
/* the mock disk */

struct entry {
    const char *path;       /* absolute, upper case */
    int attrib;
    unsigned long size;
};

/* error injections: a search of DIR\*.* fails at once, or after
 * broken_after entries (1 unless set); only the first faults times, if
 * faults is not negative */
static const char *deny_dir;
static const char *broken_dir;
static int broken_after;
static int faults;

/* whether an injected error is to happen now */
static int fault(void)
{
    if (faults == 0)
        return 0;
    if (faults > 0)
        faults--;
    return 1;
}

static const struct entry *disk;
static unsigned long clusters[26];
static int cluster_calls;
static char cwd[26][128];
static int current = 2;

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c;
}

static int same(const char *a, const char *b)
{
    for (; *a && lower(*a) == lower(*b); a++, b++)
        ;
    return lower(*a) == lower(*b);
}

static int mock_current(void)
{
    return current;
}

static unsigned long mock_cluster(int drive)
{
    cluster_calls++;
    return clusters[drive];
}

/* _fullpath: drive, "\", components with "." and ".." resolved, case
 * kept, no trailing "\" but on a root. */
static char *mock_fullpath(char *buf, const char *path, unsigned size)
{
    char tmp[512], *p, *q, *comp;
    int drive = current;
    size_t n;

    if (path[0] && path[1] == ':') {
        drive = lower(path[0]) - 'a';
        path += 2;
    }
    if (clusters[drive] == 0)
        return NULL;
    tmp[0] = '\0';
    if (*path != '\\' && *path != '/')
        strcpy(tmp, cwd[drive]);
    strcat(tmp, "\\");
    strcat(tmp, path);
    buf[0] = (char)('A' + drive);
    buf[1] = ':';
    buf[2] = '\0';
    p = tmp;
    n = 2;
    for (;;) {
        while (*p == '\\' || *p == '/')
            p++;
        if (*p == '\0')
            break;
        comp = p;
        while (*p && *p != '\\' && *p != '/')
            p++;
        if (*p)
            *p++ = '\0';
        if (strcmp(comp, ".") == 0)
            continue;
        if (strcmp(comp, "..") == 0) {
            q = strrchr(buf, '\\');
            if (q != NULL) {
                *q = '\0';
                n = (size_t)(q - buf);
            }
            continue;
        }
        if (n + 1 + strlen(comp) + 1 > size)
            return NULL;
        strcat(buf, "\\");
        strcat(buf, comp);
        n = strlen(buf);
    }
    if (n == 2) {
        if (size < 4)
            return NULL;
        strcat(buf, "\\");
    }
    return buf;
}

/* A search: the directory, the name looked for, and the next entry of
 * the table to look at (or -2 and -1 for "." and ".."), kept in the
 * record's reserved bytes as an index into this table. */
struct search {
    char dir[256];
    char fcb[11];           /* the name or pattern, as DOS matches it */
    int wild;               /* it has a "*" or "?" */
    unsigned attr;
    int next;
    int returned;
};
static struct search searches[256];
static int nsearches;

static void parent(char *dst, const char *path)
{
    const char *s = strrchr(path, '\\');

    memcpy(dst, path, (size_t)(s - path));
    dst[s - path] = '\0';
    if (strlen(dst) == 2)
        strcat(dst, "\\");
}

/*
 * A name or pattern as DOS matches them, in the 11 bytes of a directory
 * entry: eight for the name and three for the extension, upper case,
 * padded with spaces, a "*" filling the rest of its part with "?".  So
 * "*.*" matches every name, "*" and "*." only names without an
 * extension, and "A?.TXT" matches A.TXT, a "?" matching the padding.
 */
static void to_fcb(char *fcb, const char *name)
{
    int i = 0, end = 8;

    memset(fcb, ' ', 11);
    if (name[0] == '.') {       /* "." and ".." */
        memcpy(fcb, name, strlen(name));
        return;
    }
    for (; *name; name++) {
        if (*name == '.' && end == 8) {
            i = 8;
            end = 11;
        } else if (*name == '*') {
            for (; i < end; i++)
                fcb[i] = '?';
        } else if (i < end) {
            fcb[i++] = (char)(*name >= 'a' && *name <= 'z'
                              ? *name - 'a' + 'A' : *name);
        }
    }
}

static int fcb_match(const char *pattern, const char *name)
{
    char fcb[11];
    int i;

    to_fcb(fcb, name);
    for (i = 0; i < 11; i++)
        if (pattern[i] != '?' && pattern[i] != fcb[i])
            return 0;
    return 1;
}

static void fill(du_find *f, const char *name, int attrib, unsigned long size)
{
    memset(f->name, 0, sizeof f->name);
    strcpy(f->name, name);
    f->attrib = (char)attrib;
    f->size = (long)size;
}

static unsigned step(du_find *f)
{
    int id;
    struct search *s;
    char dir[256];
    const char *name;

    memcpy(&id, f->reserved, sizeof id);
    s = &searches[id];
    if (broken_dir != NULL && same(s->dir, broken_dir) &&
        s->returned >= broken_after && fault())
        return DOSERR_FAIL;
    /* "." and ".." come first, but not in a root: entries like any
     * other, which a pattern may match */
    for (; s->next < 0; s->next++) {
        name = s->next == -2 ? "." : "..";
        if (strlen(s->dir) > 3 && (s->attr & _A_SUBDIR) &&
            fcb_match(s->fcb, name)) {
            fill(f, name, _A_SUBDIR, 0);
            s->next++;
            s->returned++;
            return 0;
        }
    }
    for (; disk[s->next].path != NULL; s->next++) {
        const struct entry *e = &disk[s->next];

        parent(dir, e->path);
        if (!same(dir, s->dir))
            continue;
        name = strrchr(e->path, '\\') + 1;
        if (!fcb_match(s->fcb, name))
            continue;
        /* DOS: hidden, system and directory entries only if asked for;
         * a volume label only if asked for (some DOSes regardless) */
        if ((e->attrib & (_A_HIDDEN | _A_SYSTEM | _A_SUBDIR)) & ~s->attr)
            continue;
        fill(f, name, e->attrib, e->size);
        s->next++;
        s->returned++;
        return 0;
    }
    return s->returned == 0 && !s->wild ? DOSERR_FILE_NOT_FOUND
                                        : DOSERR_NO_MORE_FILES;
}

static int dir_exists(const char *dir)
{
    int i;

    if (strlen(dir) == 3)
        return 1;
    for (i = 0; disk[i].path != NULL; i++)
        if (same(disk[i].path, dir) && (disk[i].attrib & _A_SUBDIR))
            return 1;
    return 0;
}

static unsigned mock_findfirst(const char *path, unsigned attr, du_find *f)
{
    struct search *s;
    const char *name;
    int id = nsearches++;

    if (id >= 256)
        abort();
    s = &searches[id];
    parent(s->dir, path);
    name = strrchr(path, '\\') + 1;
    to_fcb(s->fcb, name);
    s->wild = strchr(name, '*') != NULL || strchr(name, '?') != NULL;
    s->attr = attr;
    s->next = -2;
    s->returned = 0;
    memcpy(f->reserved, &id, sizeof id);
    if (!dir_exists(s->dir))
        return DOSERR_PATH_NOT_FOUND;
    if (deny_dir != NULL && same(s->dir, deny_dir) && fault())
        return DOSERR_ACCESS_DENIED;
    return step(f);
}

static unsigned mock_findnext(du_find *f)
{
    return step(f);
}

static const struct du_ops ops = {
    mock_current, mock_cluster, mock_fullpath, mock_findfirst, mock_findnext
};

/* ------------------------------------------------------------------ */
/* running du */

static char outbuf[16384], errbuf[4096];
static int rc;

/* du.c is compiled with this for its malloc (see the Makefile): the
 * number of blocks the last run of du asked for is in mallocs */
static int mallocs;

void *counted_malloc(size_t size)
{
    mallocs++;
    return realloc(NULL, size);
}

static void slurp(FILE *fp, char *buf, size_t size)
{
    size_t n;

    rewind(fp);
    n = fread(buf, 1, size - 1, fp);
    buf[n] = '\0';
    fclose(fp);
}

/* du with the arguments, up to NULL; output in outbuf and errbuf */
static void du(const char *a, ...)
{
    static char store[32][256];
    char *args[32];
    int n = 0;
    struct options o;
    FILE *out = tmpfile(), *err = tmpfile();
    va_list ap;

    args[n++] = strcpy(store[0], "du");
    va_start(ap, a);
    for (; a != NULL; a = va_arg(ap, const char *)) {
        strcpy(store[n], a);
        args[n] = store[n];
        n++;
    }
    va_end(ap);
    nsearches = 0;
    cluster_calls = 0;
    mallocs = 0;
    if (parse_options(n, args, &o, err) != OPT_RUN)
        rc = -1;
    else
        rc = du_run(&o, n, args, &ops, out, err);
    slurp(out, outbuf, sizeof outbuf);
    slurp(err, errbuf, sizeof errbuf);
}

static int out_is(const char *want)
{
    if (strcmp(outbuf, want) == 0)
        return 1;
    printf("--- want\n%s--- got\n%s---\n", want, outbuf);
    return 0;
}

static int err_has(const char *want)
{
    if (strstr(errbuf, want) != NULL)
        return 1;
    printf("--- stderr lacks: %s\n%s---\n", want, errbuf);
    return 0;
}

/* du_within on copies of a and b in heap blocks of exactly their
 * lengths: under AddressSanitizer (make test-sanitize) a read past the
 * end of either is an error. */
static int within(const char *a, const char *b)
{
    char *pa = (char *)malloc(strlen(a) + 1);
    char *pb = (char *)malloc(strlen(b) + 1);
    int r;

    strcpy(pa, a);
    strcpy(pb, b);
    r = du_within(pa, (unsigned)strlen(a), pb, (unsigned)strlen(b));
    free(pa);
    free(pb);
    return r;
}

/* ------------------------------------------------------------------ */
/* disks */

#define D _A_SUBDIR
#define H _A_HIDDEN
#define S _A_SYSTEM

/* C: 2 KiB clusters; A: a 360 KB floppy's 1 KiB; D: 16 KiB */
static const struct entry tree[] = {
    { "C:\\VOLUME", _A_VOLID, 0 },
    { "C:\\ROOT.TXT", 0, 100 },
    { "C:\\EMPTY", D, 0 },
    { "C:\\TOP", D, 0 },
    { "C:\\TOP\\ZERO.DAT", 0, 0 },
    { "C:\\TOP\\EXACT.DAT", 0, 2048 },
    { "C:\\TOP\\OVER.DAT", 0, 2049 },
    { "C:\\TOP\\HIDDEN.SYS", H | S | _A_RDONLY, 1 },
    { "C:\\TOP\\MID", D | H, 0 },
    { "C:\\TOP\\MID\\LEAF", D, 0 },
    { "C:\\TOP\\MID\\LEAF\\BIG.BIN", 0, 10000 },
    { "C:\\TOP\\MID\\M.TXT", 0, 4096 },
    { "C:\\WORK", D, 0 },
    { "C:\\WORK\\W.TXT", 0, 3000 },
    { "A:\\FD.TXT", 0, 1500 },
    { "A:\\SUB", D, 0 },
    { "A:\\SUB\\ONE.TXT", 0, 1024 },
    { "D:\\BIG", D, 0 },
    { "D:\\BIG\\B1", 0, 4294967295UL },
    { "D:\\BIG\\B2", 0, 4294967295UL },
    { "D:\\SMALL", 0, 1 },
    { NULL, 0, 0 }
};

/* for wildcard operands: C:\W holds names with and without an
 * extension, hidden and system files, and directories of each kind;
 * in 2 KiB clusters its files are 26 KiB, GAMES 14, DOCS.DIR 2 and
 * NOEXT 2: 44 */
static const struct entry wilddisk[] = {
    { "C:\\WVOL", _A_VOLID, 0 },
    { "C:\\W", D, 0 },
    { "C:\\W\\FILE1.TXT", 0, 100 },
    { "C:\\W\\FILE2.TXT", 0, 3000 },
    { "C:\\W\\FILE10.TXT", 0, 1 },
    { "C:\\W\\FILE.TXT", 0, 1 },
    { "C:\\W\\README", 0, 5000 },
    { "C:\\W\\PROG.EXE", 0, 2048 },
    { "C:\\W\\HID.EXE", H, 1 },
    { "C:\\W\\SYS.EXE", S | _A_RDONLY, 4097 },
    { "C:\\W\\GAMES", D, 0 },
    { "C:\\W\\GAMES\\G1.DAT", 0, 10000 },
    { "C:\\W\\GAMES\\DEEP", D, 0 },
    { "C:\\W\\GAMES\\DEEP\\D.BIN", 0, 2049 },
    { "C:\\W\\DOCS.DIR", D, 0 },
    { "C:\\W\\DOCS.DIR\\A.DOC", 0, 1 },
    { "C:\\W\\NOEXT", D | H, 0 },
    { "C:\\W\\NOEXT\\N.TXT", 0, 1 },
    { "C:\\W\\EMPTYDIR", D, 0 },
    { "A:\\X.TXT", 0, 1500 },
    { "A:\\SUB", D, 0 },
    { "A:\\SUB\\ONE.TXT", 0, 1024 },
    { NULL, 0, 0 }
};

/* a directory chain deeper than DU_PATHMAX allows */
static struct entry deep[40];
static char deep_paths[40][300];

static void make_deep(void)
{
    int i;
    char p[200] = "C:";

    for (i = 0; i < 16; i++) {
        strcat(p, "\\DDDDDDDD");
        strcpy(deep_paths[i], p);
        deep[i].path = deep_paths[i];
        deep[i].attrib = D;
        deep[i].size = 0;
    }
    /* a file at each of two levels: one reachable, one too deep */
    strcat(strcpy(deep_paths[16], deep_paths[3]), "\\F.TXT");
    deep[16].path = deep_paths[16];
    deep[16].size = 1;
    strcat(strcpy(deep_paths[17], deep_paths[15]), "\\G.TXT");
    deep[17].path = deep_paths[17];
    deep[17].size = 1;
    deep[18].path = NULL;
}

/* the deepest tree du walks: 61 one-letter directories from the root.
 * The 60th is the last whose search path fits; it holds a file, a file
 * whose name does not fit, and the 61st, which holds another file. */
static struct entry chain[70];
static char chain_paths[70][140];

static void make_chain(void)
{
    int i;
    char p[140] = "C:";

    for (i = 0; i < 61; i++) {
        strcat(p, "\\A");
        strcpy(chain_paths[i], p);
        chain[i].path = chain_paths[i];
        chain[i].attrib = D;
        chain[i].size = 0;
    }
    strcat(strcpy(chain_paths[61], chain_paths[59]), "\\F");
    strcat(strcpy(chain_paths[62], chain_paths[59]), "\\LONGNAME.TXT");
    strcat(strcpy(chain_paths[63], chain_paths[60]), "\\G");
    for (i = 61; i < 64; i++) {
        chain[i].path = chain_paths[i];
        chain[i].size = 1;
    }
    chain[64].path = NULL;
}

/* a directory with many files: C:\BIG\F000.DAT of 1 byte, F001.DAT of
 * 2, and so on */
#define BIG 300
static struct entry big[BIG + 2];
static char big_paths[BIG][20];

static void make_big(void)
{
    int i;

    big[0].path = "C:\\BIG";
    big[0].attrib = D;
    for (i = 0; i < BIG; i++) {
        sprintf(big_paths[i], "C:\\BIG\\F%03d.DAT", i);
        big[i + 1].path = big_paths[i];
        big[i + 1].size = (unsigned long)i + 1;
    }
}

static int out_ends(const char *want)
{
    size_t n = strlen(outbuf), m = strlen(want);

    if (n >= m && strcmp(outbuf + n - m, want) == 0)
        return 1;
    printf("--- want at the end\n%s--- got\n%s---\n", want, outbuf);
    return 0;
}

static const struct entry emptydisk[] = {
    { NULL, 0, 0 }
};

static void reset(const struct entry *d)
{
    int i;

    disk = d;
    deny_dir = broken_dir = NULL;
    broken_after = 1;
    faults = -1;
    memset(clusters, 0, sizeof clusters);
    clusters[0] = 1024;
    clusters[2] = 2048;
    clusters[3] = 16384;
    for (i = 0; i < 26; i++)
        cwd[i][0] = '\0';
    current = 2;
}

int main(void)
{
    /* C:\ by default: directories after their contents, in directory
     * order; files rounded to 2 KiB clusters; hidden and system files
     * and directories counted; the volume label and "." and ".." not */
    reset(tree);
    du(NULL);
    CHECK(rc == RC_OK);
    CHECK(out_is(
        "        0  .\\EMPTY\n"
        "       10  .\\TOP\\MID\\LEAF\n"
        "       14  .\\TOP\\MID\n"
        "       22  .\\TOP\n"
        "        4  .\\WORK\n"
        "       28  .\n"));
    CHECK(errbuf[0] == '\0');

    /* the same, named; sizes: ROOT 2K, TOP: 0 + 2 + 4 + 2 (hidden) +
     * MID (10 + 4) = 22K, WORK 4K */
    du("C:\\", NULL);
    CHECK(rc == RC_OK);
    CHECK(out_is(
        "        0  C:\\EMPTY\n"
        "       10  C:\\TOP\\MID\\LEAF\n"
        "       14  C:\\TOP\\MID\n"
        "       22  C:\\TOP\n"
        "        4  C:\\WORK\n"
        "       28  C:\\\n"));

    /* the mock returns the volume label as some DOSes do: never shown */
    du("-a", "C:\\", NULL);
    CHECK(strstr(outbuf, "VOLUME") == NULL);
    CHECK(strstr(outbuf, "        2  C:\\ROOT.TXT\n") != NULL);

    /* -a: files too, each after its directory's earlier entries */
    du("-a", "c:\\top", NULL);
    CHECK(rc == RC_OK);
    CHECK(out_is(
        "        0  c:\\top\\ZERO.DAT\n"
        "        2  c:\\top\\EXACT.DAT\n"
        "        4  c:\\top\\OVER.DAT\n"
        "        2  c:\\top\\HIDDEN.SYS\n"
        "       10  c:\\top\\MID\\LEAF\\BIG.BIN\n"
        "       10  c:\\top\\MID\\LEAF\n"
        "        4  c:\\top\\MID\\M.TXT\n"
        "       14  c:\\top\\MID\n"
        "       22  c:\\top\n"));

    /* -b: the lengths, in bytes: 0 + 2048 + 2049 + 1 + 10000 + 4096 */
    du("-b", "C:\\TOP", NULL);
    CHECK(out_is(
        "    10000  C:\\TOP\\MID\\LEAF\n"
        "    14096  C:\\TOP\\MID\n"
        "    18194  C:\\TOP\n"));
    /* --apparent-size in KiB rounds the total up, not each file */
    du("--apparent-size", "-s", "C:\\TOP", NULL);
    CHECK(out_is("       18  C:\\TOP\n"));
    du("-bh", "-s", "C:\\TOP", NULL);
    CHECK(out_is("  17.8KiB  C:\\TOP\n"));
    /* -h: allocated */
    du("-hs", "C:\\TOP", NULL);
    CHECK(out_is("  22.0KiB  C:\\TOP\n"));

    /* -s: one line per operand */
    du("-s", "C:\\", "C:\\TOP\\MID", NULL);
    CHECK(rc == RC_OK);
    CHECK(out_is(
        "       28  C:\\\n"
        "       14  C:\\TOP\\MID\n"));

    /* display names keep the operand as given */
    du("-s", "c:top\\", "\\TOP\\.\\MID\\LEAF", "c:", NULL);
    CHECK(out_is(
        "       22  c:top\\\n"
        "       10  \\TOP\\.\\MID\\LEAF\n"
        "       28  c:\n"));
    du("c:top\\mid", NULL);
    CHECK(out_is(
        "       10  c:top\\mid\\LEAF\n"
        "       14  c:top\\mid\n"));
    du("C:", NULL);
    CHECK(strstr(outbuf, "       22  C:TOP\n") != NULL);
    /* relative to the current directory */
    strcpy(cwd[2], "\\TOP");
    du("-s", ".", "MID", "..\\WORK", NULL);
    CHECK(out_is(
        "       22  .\n"
        "       14  MID\n"
        "        4  ..\\WORK\n"));
    du("-a", "..", NULL);
    CHECK(strstr(outbuf, "        2  ..\\ROOT.TXT\n") != NULL);
    CHECK(strstr(outbuf, "       28  ..\n") != NULL);
    cwd[2][0] = '\0';

    /* a file operand: its own line, even with -s */
    du("C:\\TOP\\OVER.DAT", "-s", "c:\\top\\zero.dat", "C:\\TOP\\HIDDEN.SYS",
       NULL);
    CHECK(rc == RC_OK);
    CHECK(out_is(
        "        4  C:\\TOP\\OVER.DAT\n"
        "        0  c:\\top\\zero.dat\n"
        "        2  C:\\TOP\\HIDDEN.SYS\n"));
    du("-b", "C:\\TOP\\OVER.DAT", NULL);
    CHECK(out_is("     2049  C:\\TOP\\OVER.DAT\n"));
    /* a hidden directory operand */
    du("-s", "C:\\TOP\\MID", NULL);
    CHECK(out_is("       14  C:\\TOP\\MID\n"));

    /* an empty directory, and an empty root */
    du("C:\\EMPTY", NULL);
    CHECK(rc == RC_OK && out_is("        0  C:\\EMPTY\n"));
    reset(emptydisk);
    du("A:\\", NULL);
    CHECK(rc == RC_OK && out_is("        0  A:\\\n"));
    CHECK(errbuf[0] == '\0');

    /* -c: a grand total; the cluster size of each operand's drive */
    reset(tree);
    du("-c", "A:\\", "C:\\WORK", NULL);
    CHECK(rc == RC_OK);
    CHECK(out_is(
        "        1  A:\\SUB\n"
        "        3  A:\\\n"
        "        4  C:\\WORK\n"
        "        7  total\n"));
    /* each drive's cluster size is asked for once */
    du("-s", "C:\\TOP", "C:\\WORK", "A:\\SUB", "C:\\", NULL);
    CHECK(cluster_calls == 2);

    /* overlapping operands: shown in full, counted once in the total */
    du("-sc", "C:\\TOP\\MID", "C:\\", "C:\\TOP", NULL);
    CHECK(out_is(
        "       14  C:\\TOP\\MID\n"
        "       28  C:\\\n"
        "       22  C:\\TOP\n"
        "       28  total\n"));
    du("-sc", "C:\\TOP", "c:\\top", "C:\\TOP\\..\\TOP\\MID", NULL);
    CHECK(strstr(outbuf, "       22  total\n") != NULL);
    du("-sc", "C:\\TOP\\EXACT.DAT", "C:\\TOP", NULL);
    CHECK(strstr(outbuf, "       22  total\n") != NULL);
    du("-sc", "C:\\TOP", "C:\\WORK", "C:\\TOP\\EXACT.DAT", NULL);
    CHECK(strstr(outbuf, "       26  total\n") != NULL);
    /* C:\TOPX is not inside C:\TOP */
    CHECK(within("C:\\TOP\\X", "C:\\TOP"));
    CHECK(within("C:\\TOP", "c:\\top"));
    CHECK(within("C:\\TOP", "C:\\"));
    CHECK(!within("C:\\TOPX", "C:\\TOP"));
    CHECK(!within("C:\\TOP", "C:\\TOP\\X"));
    CHECK(!within("D:\\TOP", "C:\\"));
    CHECK(!within("C:\\", "C:\\TOP"));
    /* the ends of the paths: a shorter than b, a prefix of it, empty */
    CHECK(within("C:\\TOP", "C:\\TOP"));
    CHECK(within("C:\\TOP\\", "C:\\TOP"));
    CHECK(within("C:\\", "C:\\"));
    CHECK(within("C:\\A", "C:\\"));
    CHECK(!within("C:\\TO", "C:\\TOP"));
    CHECK(!within("C:", "C:\\"));
    CHECK(!within("C", "C:\\TOP\\MID\\LEAF"));
    CHECK(!within("", "C:\\"));
    CHECK(!within("C:\\", ""));
    CHECK(!within("", ""));
    CHECK(!within("C:\\TOP", "C:\\TOQ"));
    CHECK(!within("C:\\TOP.X", "C:\\TOP"));
    /* -c with one operand, and with none */
    du("-c", "-s", NULL);
    CHECK(out_is("       28  .\n       28  total\n"));

    /* totals over 4 GiB: two files of 4 GiB - 1 in 16 KiB clusters */
    du("-a", "D:\\", NULL);
    CHECK(out_is(
        "  4194304  D:\\BIG\\B1\n"
        "  4194304  D:\\BIG\\B2\n"
        "  8388608  D:\\BIG\n"
        "       16  D:\\SMALL\n"
        "  8388624  D:\\\n"));
    du("-b", "-s", "-c", "D:\\", "D:\\BIG", NULL);
    CHECK(out_is(
        "8589934591  D:\\\n"
        "8589934590  D:\\BIG\n"
        "8589934591  total\n"));
    du("-sh", "D:\\", NULL);
    CHECK(out_is("   8.1GiB  D:\\\n"));

    /* errors: an invalid drive, a missing path; the rest still reported */
    du("-s", "Q:\\", "C:\\WORK", "C:\\NOSUCH", "C:\\NO\\SUCH", "C:\\WORK", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is(
        "        4  C:\\WORK\n"
        "        4  C:\\WORK\n"));
    CHECK(err_has("du: Q:\\: drive Q: is invalid or not ready\n"));
    CHECK(err_has("du: C:\\NOSUCH: no such file or directory\n"));
    CHECK(err_has("du: C:\\NO\\SUCH: no such file or directory\n"));
    /* a failed operand is not in the total */
    du("-sc", "Q:", "C:\\WORK", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is("        4  C:\\WORK\n        4  total\n"));
    /* the current drive invalid */
    current = 16;
    du(NULL);
    CHECK(rc == RC_FAIL && out_is(""));
    CHECK(err_has("du: .: drive Q: is invalid or not ready\n"));
    current = 2;

    /* a directory that cannot be read: reported, the rest counted */
    deny_dir = "C:\\TOP\\MID";
    du("C:\\TOP", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is(
        "        0  C:\\TOP\\MID\n"
        "        8  C:\\TOP\n"));
    CHECK(err_has("du: C:\\TOP\\MID: access denied\n"));
    deny_dir = NULL;
    /* a search that fails part way */
    broken_dir = "C:\\TOP";
    du("-a", "C:\\TOP", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(err_has("du: C:\\TOP: disk error\n"));
    CHECK(strstr(outbuf, "C:\\TOP\n") != NULL);
    broken_dir = NULL;

    /* too deep: reported and skipped, never overrun; the levels that
     * fit are counted */
    make_deep();
    reset(deep);
    du("-s", "C:\\", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is("        2  C:\\\n"));
    CHECK(err_has(": path too long\n"));
    CHECK(strlen(errbuf) < 1024);
    /* an operand that is too long itself */
    du("C:\\DDDDDDDD\\DDDDDDDD\\DDDDDDDD\\DDDDDDDD\\DDDDDDDD\\DDDDDDDD"
       "\\DDDDDDDD\\DDDDDDDD\\DDDDDDDD\\DDDDDDDD\\DDDDDDDD\\DDDDDDDD"
       "\\DDDDDDDD\\DDDDDDDD\\DDDDDDDD", NULL);
    CHECK(rc == RC_FAIL && out_is(""));
    CHECK(err_has(": path too long\n"));

    /*
     * -c when operands overlap and a walk fails in part: the total is
     * never more than is on the disk, and takes what was counted inside
     * a partly read operand when that is more than it found itself
     */
    reset(tree);
    /* C:\TOP fails before it reaches MID, which is read by itself */
    broken_dir = "C:\\TOP";
    du("-sc", "C:\\TOP", "C:\\TOP\\MID", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is(
        "        0  C:\\TOP\n"
        "       14  C:\\TOP\\MID\n"
        "       14  total\n"));
    CHECK(strcmp(errbuf, "du: C:\\TOP: disk error\n") == 0);
    /* in either order */
    du("-sc", "C:\\TOP\\MID", "C:\\TOP", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is(
        "       14  C:\\TOP\\MID\n"
        "        0  C:\\TOP\n"
        "       14  total\n"));
    /* and with a file operand inside it: 14 + 4 */
    du("-sc", "C:\\TOP", "C:\\TOP\\MID", "C:\\TOP\\OVER.DAT", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(strstr(outbuf, "       18  total\n") != NULL);
    /* in bytes: 14096 */
    du("-sbc", "C:\\TOP", "C:\\TOP\\MID", NULL);
    CHECK(strstr(outbuf, "    14096  total\n") != NULL);
    /* the same operand twice, read in full only the first time, or only
     * the second */
    faults = 1;
    du("-sc", "C:\\TOP", "C:\\TOP", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is(
        "        0  C:\\TOP\n"
        "       22  C:\\TOP\n"
        "       22  total\n"));
    broken_after = 3;       /* ".", "..", ZERO.DAT */
    faults = 1;
    du("-sc", "c:\\top", "C:\\TOP\\MID", "C:\\TOP", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(strstr(outbuf, "       22  total\n") != NULL);
    faults = -1;
    /* the root fails after TOP, before WORK: a mid-directory error */
    broken_dir = "C:\\";
    broken_after = 4;       /* VOLUME, ROOT.TXT, EMPTY, TOP */
    du("-sc", "C:\\", "C:\\TOP", NULL);
    CHECK(rc == RC_FAIL);
    /* TOP was counted before the failure: not counted twice */
    CHECK(out_is(
        "       24  C:\\\n"
        "       22  C:\\TOP\n"
        "       24  total\n"));
    CHECK(strcmp(errbuf, "du: C:\\: disk error\n") == 0);
    /* WORK was not, but du cannot know: the larger, a lower bound */
    du("-sc", "C:\\", "C:\\WORK", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(strstr(outbuf, "       24  total\n") != NULL);
    /* both: 22 + 4 is more than the root's own 24 */
    du("-sc", "C:\\TOP", "C:\\", "C:\\WORK", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(strstr(outbuf, "       26  total\n") != NULL);
    /* nested three deep: MID is inside TOP inside the root, once */
    du("-sc", "C:\\TOP\\MID", "C:\\", "C:\\WORK", "C:\\TOP", "C:\\TOP\\MID",
       NULL);
    CHECK(strstr(outbuf, "       26  total\n") != NULL);
    /* a directory that cannot be read, inside and as an operand: TOP
     * without MID is 8, MID by itself 0 */
    broken_dir = NULL;
    deny_dir = "C:\\TOP\\MID";
    du("-sc", "C:\\TOP", "C:\\TOP\\MID", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is(
        "        8  C:\\TOP\n"
        "        0  C:\\TOP\\MID\n"
        "        8  total\n"));
    CHECK(strcmp(errbuf, "du: C:\\TOP\\MID: access denied\n"
                         "du: C:\\TOP\\MID: access denied\n") == 0);
    /* an operand on another drive is added as before: 8 + 3 */
    du("-sc", "C:\\TOP\\MID", "A:\\", "C:\\TOP", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(strstr(outbuf, "       11  total\n") != NULL);
    /* MID can be read the second time.  All 22 KiB of TOP have now been
     * seen, 8 and 14, but du cannot tell that the 8 were not in MID:
     * the larger, 14, which is the lower bound it is sure of */
    faults = 1;
    du("-sc", "C:\\TOP", "C:\\TOP\\MID", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is(
        "        8  C:\\TOP\n"
        "       14  C:\\TOP\\MID\n"
        "       14  total\n"));
    CHECK(strcmp(errbuf, "du: C:\\TOP\\MID: access denied\n") == 0);
    deny_dir = NULL;
    faults = -1;

    /* the deepest tree: every level that fits is walked and counted,
     * one line each, and the two that do not fit are reported */
    make_chain();
    reset(chain);
    du("-a", "C:\\", NULL);
    CHECK(rc == RC_FAIL);
    {
        char want[16384], *p = want;
        int i;

        p += sprintf(p, "        0  %s\n", chain_paths[60]);
        p += sprintf(p, "        2  %s\n", chain_paths[61]);
        for (i = 59; i >= 0; i--)
            p += sprintf(p, "        2  %s\n", chain_paths[i]);
        sprintf(p, "        2  C:\\\n");
        CHECK(out_is(want));
        sprintf(want, "du: %s: path too long\ndu: %s: path too long\n",
                chain_paths[60], chain_paths[62]);
        CHECK(strcmp(errbuf, want) == 0);
    }
    /* a search that fails part way, at the bottom */
    broken_dir = chain_paths[59];
    du("-s", "C:\\", NULL);
    CHECK(rc == RC_FAIL && out_is("        0  C:\\\n"));
    {
        char want[200];

        sprintf(want, "du: %s: disk error\n", chain_paths[59]);
        CHECK(strcmp(errbuf, want) == 0);
    }
    broken_dir = NULL;

    /*
     * wildcard operands: each match is an operand, in directory order
     */
    reset(wilddisk);
    strcpy(cwd[2], "\\W");
    /* every name, hidden and system ones too; not "." and ".." */
    du("-s", "*.*", NULL);
    CHECK(rc == RC_OK);
    CHECK(out_is(
        "        2  FILE1.TXT\n"
        "        4  FILE2.TXT\n"
        "        2  FILE10.TXT\n"
        "        2  FILE.TXT\n"
        "        6  README\n"
        "        2  PROG.EXE\n"
        "        2  HID.EXE\n"
        "        6  SYS.EXE\n"
        "       14  GAMES\n"
        "        2  DOCS.DIR\n"
        "        2  NOEXT\n"
        "        0  EMPTYDIR\n"));
    CHECK(errbuf[0] == '\0');
    /* without -s a matched directory is walked like any operand, while
     * the search for the next match goes on; the pattern is not applied
     * below it.  A matched file has its line without -a */
    du("G*.*", "*.EXE", NULL);
    CHECK(rc == RC_OK);
    CHECK(out_is(
        "        4  GAMES\\DEEP\n"
        "       14  GAMES\n"
        "        2  PROG.EXE\n"
        "        2  HID.EXE\n"
        "        6  SYS.EXE\n"));
    du("-a", "*.DIR", "GAMES\\*.*", NULL);
    CHECK(out_is(
        "        2  DOCS.DIR\\A.DOC\n"
        "        2  DOCS.DIR\n"
        "       10  GAMES\\G1.DAT\n"
        "        4  GAMES\\DEEP\\D.BIN\n"
        "        4  GAMES\\DEEP\n"));
    /* DOS's matching, not a Unix shell's: "?" matches the padding of a
     * shorter name, and "*" alone only names without an extension */
    du("file?.txt", NULL);
    CHECK(out_is(
        "        2  FILE1.TXT\n"
        "        4  FILE2.TXT\n"
        "        2  FILE.TXT\n"));
    du("-s", "*", NULL);
    CHECK(out_is(
        "        6  README\n"
        "       14  GAMES\n"
        "        2  NOEXT\n"
        "        0  EMPTYDIR\n"));
    du("-s", "*.", "????.*", NULL);
    CHECK(out_is(
        "        6  README\n"
        "       14  GAMES\n"
        "        2  NOEXT\n"
        "        0  EMPTYDIR\n"
        "        2  FILE.TXT\n"
        "        2  PROG.EXE\n"
        "        2  HID.EXE\n"
        "        6  SYS.EXE\n"
        "        2  DOCS.DIR\n"));
    /* units and apparent sizes */
    du("-b", "*.EXE", NULL);
    CHECK(out_is(
        "     2048  PROG.EXE\n"
        "        1  HID.EXE\n"
        "     4097  SYS.EXE\n"));
    du("-sh", "G*", NULL);
    CHECK(out_is("  14.0KiB  GAMES\n"));
    /* names keep the operand as given up to the pattern: absolute,
     * relative to a directory, to another drive's directory, to "..",
     * with "/" */
    du("-s", "c:\\w\\g*.*", "C:\\W\\GAMES\\*.*", NULL);
    CHECK(out_is(
        "       14  c:\\w\\GAMES\n"
        "       10  C:\\W\\GAMES\\G1.DAT\n"
        "        4  C:\\W\\GAMES\\DEEP\n"));
    du("-s", "games\\*.dat", ".\\*.DIR", "c:*.exe", "C:/W/G*.*", NULL);
    CHECK(out_is(
        "       10  games\\G1.DAT\n"
        "        2  .\\DOCS.DIR\n"
        "        2  c:PROG.EXE\n"
        "        2  c:HID.EXE\n"
        "        6  c:SYS.EXE\n"
        "       14  C:/W/GAMES\n"));
    strcpy(cwd[0], "\\SUB");
    du("a:*.*", "A:\\*.*", "A:..\\*.TXT", NULL);
    CHECK(rc == RC_OK);
    CHECK(out_is(
        "        1  a:ONE.TXT\n"
        "        2  A:\\X.TXT\n"
        "        1  A:\\SUB\n"
        "        2  A:..\\X.TXT\n"));
    cwd[0][0] = '\0';
    strcpy(cwd[2], "\\W\\GAMES");
    du("-s", "..\\*.EXE", "\\*.*", NULL);
    CHECK(out_is(
        "        2  ..\\PROG.EXE\n"
        "        2  ..\\HID.EXE\n"
        "        6  ..\\SYS.EXE\n"
        "       44  \\W\n"));
    strcpy(cwd[2], "\\W");

    /* -c: every match counts once, with other patterns and with the
     * operands they are inside or around */
    du("-sc", "*.EXE", NULL);
    CHECK(out_is(
        "        2  PROG.EXE\n"
        "        2  HID.EXE\n"
        "        6  SYS.EXE\n"
        "       10  total\n"));
    du("-sc", "*.EXE", "*.TXT", NULL);
    CHECK(strstr(outbuf, "       20  total\n") != NULL);
    du("-sc", "*.*", NULL);
    CHECK(strstr(outbuf, "       44  total\n") != NULL);
    du("-sc", "*.*", "GAMES", "C:\\W\\GAMES\\DEEP", "*.EXE", "g*.*", NULL);
    CHECK(rc == RC_OK);
    CHECK(strstr(outbuf, "       44  total\n") != NULL);
    du("-sc", "GAMES\\*.*", "C:\\W", "*.*", NULL);
    CHECK(strstr(outbuf, "       44  total\n") != NULL);
    du("-sc", "G*.*", "GAMES\\*.*", "PROG.EXE", "P*.EXE", NULL);
    CHECK(out_is(
        "       14  GAMES\n"
        "       10  GAMES\\G1.DAT\n"
        "        4  GAMES\\DEEP\n"
        "        2  PROG.EXE\n"
        "        2  PROG.EXE\n"
        "       16  total\n"));
    du("-sbc", "*.EXE", "A:\\*.*", NULL);
    CHECK(strstr(outbuf, "     8670  total\n") != NULL);

    /* a pattern that matches nothing: an error naming it, and the
     * other operands are still reported */
    du("-sc", "*.ZZZ", "PROG.EXE", "Z?", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is(
        "        2  PROG.EXE\n"
        "        2  total\n"));
    CHECK(strcmp(errbuf, "du: *.ZZZ: no match\n"
                         "du: Z?: no match\n") == 0);
    /* an empty directory has only "." and "..", and a root's volume
     * label is not a match */
    du("EMPTYDIR\\*.*", "C:\\WV*.*", NULL);
    CHECK(rc == RC_FAIL && out_is(""));
    CHECK(strcmp(errbuf, "du: EMPTYDIR\\*.*: no match\n"
                         "du: C:\\WV*.*: no match\n") == 0);
    /* a directory that is not there, a drive that is not */
    du("-s", "NOSUCH\\*.*", "Q:*.*", "*.EXE", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(strstr(outbuf, "        6  SYS.EXE\n") != NULL);
    CHECK(strcmp(errbuf, "du: NOSUCH\\*.*: no such file or directory\n"
                         "du: Q:*.*: drive Q: is invalid or not ready\n")
          == 0);
    reset(emptydisk);
    du("A:\\*.*", NULL);
    CHECK(rc == RC_FAIL && out_is(""));
    CHECK(strcmp(errbuf, "du: A:\\*.*: no match\n") == 0);
    /* a wildcard in a directory name is refused before anything is read */
    reset(wilddisk);
    du("-s", "C:\\W\\PROG.EXE", "C:\\*\\PROG.EXE", NULL);
    CHECK(rc == -1 && out_is(""));
    CHECK(err_has("du: wildcards are only expanded in the last name of "
                  "'C:\\*\\PROG.EXE'\n"));
    CHECK(nsearches == 0);

    /* the search for matches fails part way: what was matched is
     * reported, and the error names the pattern */
    strcpy(cwd[2], "\\W");
    broken_dir = "C:\\W";
    broken_after = 2;
    du("-sc", "*.TXT", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(out_is(
        "        2  FILE1.TXT\n"
        "        4  FILE2.TXT\n"
        "        6  total\n"));
    CHECK(strcmp(errbuf, "du: *.TXT: disk error\n") == 0);
    broken_dir = NULL;
    /* a matched directory that cannot be read: the rest is matched */
    deny_dir = "C:\\W\\GAMES";
    du("-s", "*.*", NULL);
    CHECK(rc == RC_FAIL);
    CHECK(strstr(outbuf, "        0  GAMES\n        2  DOCS.DIR\n") != NULL);
    CHECK(strcmp(errbuf, "du: GAMES: access denied\n") == 0);
    deny_dir = NULL;

    /* one pattern with many matches: they cannot overlap, so the total
     * is added up as they come and nothing is kept for any of them */
    make_big();
    reset(big);
    du("-sc", "C:\\BIG\\*.*", NULL);
    CHECK(rc == RC_OK && errbuf[0] == '\0');
    CHECK(mallocs == 0);
    CHECK(strstr(outbuf, "        2  C:\\BIG\\F000.DAT\n") == outbuf);
    CHECK(out_ends("        2  C:\\BIG\\F299.DAT\n"
                   "      600  total\n"));
    du("-sbc", "C:\\BIG\\*.*", NULL);
    CHECK(rc == RC_OK && mallocs == 0);
    CHECK(out_ends("      300  C:\\BIG\\F299.DAT\n"
                   "    45150  total\n"));
    /* the search fails after 200 of them (and "." and ".."): the total
     * is of those 200 */
    broken_dir = "C:\\BIG";
    broken_after = 202;
    du("-sc", "C:\\BIG\\*.*", NULL);
    CHECK(rc == RC_FAIL && mallocs == 0);
    CHECK(strcmp(errbuf, "du: C:\\BIG\\*.*: disk error\n") == 0);
    CHECK(out_ends("        2  C:\\BIG\\F199.DAT\n"
                   "      400  total\n"));
    du("-sbc", "C:\\BIG\\*.*", NULL);
    CHECK(rc == RC_FAIL && mallocs == 0);
    CHECK(out_ends("      200  C:\\BIG\\F199.DAT\n"
                   "    20100  total\n"));
    broken_dir = NULL;
    /* one operand without a pattern keeps nothing either */
    du("-sc", "C:\\BIG", NULL);
    CHECK(rc == RC_OK && mallocs == 0);
    CHECK(out_is("      600  C:\\BIG\n"
                 "      600  total\n"));
    /* with another operand the matches are kept, one block each, and
     * counted once though C:\BIG holds them all */
    du("-sc", "C:\\BIG\\*.*", "C:\\BIG", NULL);
    CHECK(rc == RC_OK && mallocs == BIG + 1);
    CHECK(out_ends("      600  C:\\BIG\n"
                   "      600  total\n"));
    du("-sbc", "C:\\BIG", "C:\\BIG\\F1*.*", NULL);
    CHECK(rc == RC_OK && mallocs == 101);
    CHECK(out_ends("    45150  total\n"));

    /* matches at the end of the path limit: the one that fits is
     * reported, the directory that cannot be searched and the name
     * that is too long are errors */
    reset(chain);
    {
        char arg[160], want[600];

        sprintf(arg, "%s\\*.*", chain_paths[59]);
        du("-s", arg, NULL);
        CHECK(rc == RC_FAIL);
        sprintf(want, "        0  %s\n        2  %s\n",
                chain_paths[60], chain_paths[61]);
        CHECK(out_is(want));
        sprintf(want, "du: %s: path too long\ndu: %s: path too long\n",
                chain_paths[60], chain_paths[62]);
        CHECK(strcmp(errbuf, want) == 0);
    }

    /* write errors */
    {
        struct options o;
        char *args[2];
        FILE *ro = fopen("/dev/null", "r"), *err = tmpfile();

        reset(tree);
        args[0] = (char *)"du";
        args[1] = (char *)"C:\\WORK";
        parse_options(2, args, &o, err);
        CHECK(du_run(&o, 2, args, &ops, ro, err) == RC_FATAL);
        slurp(err, errbuf, sizeof errbuf);
        CHECK(err_has("du: write error\n"));
        fclose(ro);
    }

    return UNIT_DONE();
}
