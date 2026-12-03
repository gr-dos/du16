#include <stdlib.h>
#include <string.h>
#include "du.h"
#include "out.h"

/* Space counted for a file or a tree. */
struct tot {
    dusize_t alloc;         /* allocated: rounded up to clusters */
    dusize_t bytes;         /* logical: the files' lengths */
};

/* An operand, for the grand total. */
struct seen {
    char *path;             /* absolute; NULL if it could not be read */
    unsigned len;           /* of path; 0 once it is in the grand total */
    struct tot t;           /* what its walk counted */
    struct tot in;          /* what the operands inside it come to */
};

struct walk {
    const struct options *o;
    const struct du_ops *ops;
    FILE *out, *err;
    const char *arg;        /* the operand as given, for display */
    unsigned base;          /* length of the operand's absolute path */
    unsigned long cluster;  /* bytes per cluster on its drive */
    int rc;
};

/* A directory being walked: one for each level. */
struct level {
    struct tot t;           /* its files, and its directories' so far */
    unsigned len;           /* the length of its path */
    unsigned sub;           /* and of its path with a "\" */
};

/* The path being walked, absolute, and a search record and the state
 * of each level: static, and the walk is a loop, not a recursion, so
 * the stack du needs does not depend on the depth of the tree
 * (docs/STACK.md). */
static char path[DU_PATHMAX];
static du_find finds[DU_MAXDEPTH];
static struct level levels[DU_MAXDEPTH];

static void add(struct tot *t, const struct tot *u)
{
    t->alloc += u->alloc;
    t->bytes += u->bytes;
}

static int is_sep(int c)
{
    return c == '\\' || c == '/' || c == ':';
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c;
}

int du_within(const char *a, const char *b)
{
    size_t i, n = strlen(b);

    if (n == 0)
        return 0;
    for (i = 0; i < n; i++)
        if (lower((unsigned char)a[i]) != lower((unsigned char)b[i]))
            return 0;
    return a[n] == '\0' || a[n] == '\\' || b[n - 1] == '\\';
}

/* Writes the display name of path: the operand as given, then the part
 * of path below the operand, if any. */
static void put_name(struct walk *w, FILE *fp)
{
    const char *rel = path + w->base;
    size_t n = strlen(w->arg);

    fputs(w->arg, fp);
    if (*rel == '\0')
        return;
    if (*rel == '\\')
        rel++;
    if (n > 0 && !is_sep(w->arg[n - 1]))
        fputc('\\', fp);
    fputs(rel, fp);
}

static void line(struct walk *w, const struct tot *t)
{
    char size[24];

    fmt_size(size, w->o->apparent ? t->bytes : t->alloc, w->o->unit);
    put(w->out, size, "  ", NULL);
    put_name(w, w->out);
    fputc('\n', w->out);
}

static const char *dos_error(unsigned e, char *buf)
{
    switch (e) {
    case DOSERR_FILE_NOT_FOUND:
        return "file not found";
    case DOSERR_PATH_NOT_FOUND:
        return "path not found";
    case DOSERR_ACCESS_DENIED:
        return "access denied";
    case DOSERR_INVALID_DRIVE:
        return "invalid drive";
    case DOSERR_NOT_READY:
        return "drive not ready";
    case DOSERR_FAIL:
        return "disk error";
    }
    strcpy(buf, "DOS error ");
    fmt_u64(buf + strlen(buf), e);
    return buf;
}

/* A diagnostic about path, which the walk does not count in full. */
static void fail(struct walk *w, const char *why)
{
    fputs("du: ", w->err);
    put_name(w, w->err);
    put(w->err, ": ", why, "\n", NULL);
    w->rc = RC_FAIL;
}

static void file(struct walk *w, const du_find *f, struct tot *t)
{
    unsigned long size = (unsigned long)f->size;

    t->alloc = du_alloc(size, w->cluster);
    t->bytes = size;
}

static int dots(const char *name)
{
    return name[0] == '.' &&
        (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'));
}

/* A diagnostic for a search of path that ended with the DOS error e. */
static void fail_dos(struct walk *w, unsigned e)
{
    char buf[24];

    fail(w, dos_error(e, buf));
}

/* A diagnostic for the entry name of the directory path[0..sub), which
 * the walk leaves out. */
static void fail_name(struct walk *w, unsigned sub, const char *name)
{
    path[sub] = '\0';
    fputs("du: ", w->err);
    put_name(w, w->err);
    put(w->err, name, ": path too long\n", NULL);
    w->rc = RC_FAIL;
}

/* Starts on the directory path[0..len) as level depth of the walk.
 * depth is less than DU_MAXDEPTH.  Returns what the search for its
 * first entry did: 0, or a DOS error code (no more files, if the path
 * is too long to search, which has been reported). */
static unsigned enter(struct walk *w, unsigned len, unsigned depth)
{
    struct level *l = &levels[depth];
    unsigned sub = len;

    l->t.alloc = l->t.bytes = 0;
    l->len = len;
    if (path[len - 1] != '\\')
        path[sub++] = '\\';
    /* room for "*.*" and the terminator */
    if (sub + 4 > DU_PATHMAX) {
        path[len] = '\0';
        fail(w, "path too long");
        return DOSERR_NO_MORE_FILES;
    }
    l->sub = sub;
    strcpy(path + sub, "*.*");
    return w->ops->findfirst(path, DU_ATTRS, &finds[depth]);
}

/*
 * Sets t to the files of the directory path[0..len), and of the
 * directories below it, writing a line for each directory (and, with
 * -a, each file) after its contents, as Unix du does.  path is as it was
 * on return.
 */
static void walk(struct walk *w, unsigned len, struct tot *t)
{
    struct level *l;
    du_find *f;
    struct tot u;
    unsigned depth = 0, n, e;

    e = enter(w, len, 0);
    for (;;) {
        l = &levels[depth];
        f = &finds[depth];
        if (e != 0) {
            /* the end of this directory */
            path[l->len] = '\0';
            /* an empty root has no "." entry, so its search finds
             * nothing */
            if (e != DOSERR_NO_MORE_FILES && e != DOSERR_FILE_NOT_FOUND)
                fail_dos(w, e);
            if (depth == 0)
                break;
            if (!w->o->summary)
                line(w, &l->t);
            add(&levels[depth - 1].t, &l->t);
            depth--;
            e = w->ops->findnext(&finds[depth]);
            continue;
        }
        if (!(f->attrib & _A_VOLID) && !dots(f->name)) {
            n = (unsigned)strlen(f->name);
            /* the path limit keeps a walk above the last level: a
             * directory at level d has a path of 2 + 2d characters or
             * more */
            if (l->sub + n + 1 > DU_PATHMAX ||
                ((f->attrib & _A_SUBDIR) && depth + 1 >= DU_MAXDEPTH)) {
                fail_name(w, l->sub, f->name);
            } else if (f->attrib & _A_SUBDIR) {
                memcpy(path + l->sub, f->name, n + 1);
                e = enter(w, l->sub + n, ++depth);
                continue;
            } else {
                memcpy(path + l->sub, f->name, n + 1);
                file(w, f, &u);
                if (w->o->all)
                    line(w, &u);
                add(&l->t, &u);
            }
        }
        e = w->ops->findnext(f);
    }
    *t = levels[0].t;
}

/* Reports one operand.  Returns 0 if it was found (the walk may still
 * have failed in part), with its total in t. */
static int operand(struct walk *w, unsigned long *clusters, struct tot *t)
{
    int drive = operand_drive(w->arg);
    unsigned e;
    char letter[2], buf[24];

    t->alloc = t->bytes = 0;
    if (drive == DRIVE_CURRENT)
        drive = w->ops->current_drive();
    if (drive < 0 || drive > 25) {
        put(w->err, "du: ", w->arg, ": invalid drive\n", NULL);
        w->rc = RC_FAIL;
        return -1;
    }
    if (clusters[drive] == 0)
        clusters[drive] = w->ops->cluster_size(drive);
    if (clusters[drive] == 0) {
        letter[0] = (char)('A' + drive);
        letter[1] = '\0';
        put(w->err, "du: ", w->arg, ": drive ", letter,
            ": is invalid or not ready\n", NULL);
        w->rc = RC_FAIL;
        return -1;
    }
    w->cluster = clusters[drive];
    if (w->ops->fullpath(path, w->arg, DU_PATHMAX) == NULL) {
        put(w->err, "du: ", w->arg, ": path too long\n", NULL);
        w->rc = RC_FAIL;
        return -1;
    }
    w->base = (unsigned)strlen(path);
    /* a root is not in any directory, so it cannot be searched for */
    if (w->base != 3) {
        e = w->ops->findfirst(path, DU_ATTRS, &finds[0]);
        if (e == DOSERR_FILE_NOT_FOUND || e == DOSERR_PATH_NOT_FOUND ||
            e == DOSERR_NO_MORE_FILES) {
            put(w->err, "du: ", w->arg, ": no such file or directory\n",
                NULL);
            w->rc = RC_FAIL;
            return -1;
        }
        if (e != 0) {
            put(w->err, "du: ", w->arg, ": ", dos_error(e, buf), "\n", NULL);
            w->rc = RC_FAIL;
            return -1;
        }
        if (!(finds[0].attrib & _A_SUBDIR)) {
            file(w, &finds[0], t);
            line(w, t);
            return 0;
        }
    }
    walk(w, w->base, t);
    line(w, t);
    return 0;
}

/* The larger of each of t's counts and u's, in t. */
static void larger(struct tot *t, const struct tot *u)
{
    if (u->alloc > t->alloc)
        t->alloc = u->alloc;
    if (u->bytes > t->bytes)
        t->bytes = u->bytes;
}

/*
 * The grand total: the space in the union of the operands, each file
 * counted once.  An operand inside another one (or the same as it)
 * adds nothing to a complete count of the outer one, which already
 * holds its files.  But the outer one's walk may have failed in part,
 * and then what was counted inside it may be more than it found
 * itself; du does not know which files a partial walk counted, so it
 * cannot add the two.  An operand therefore comes to the larger of its
 * own count and the sum of the operands directly inside it, worked out
 * the same way: all of it is on the disk, and nothing is counted
 * twice.  For a complete walk that is its own count.
 *
 * Operands are taken longest path first, so those inside an operand
 * are done before it, and each is added to the nearest operand around
 * it: the one with the longest path, or to the total if there is none.
 */
static void grand_total(struct walk *w, struct seen *s, int n)
{
    struct tot t;
    int i, j, k;
    char size[24];

    t.alloc = t.bytes = 0;
    for (;;) {
        i = -1;
        for (j = 0; j < n; j++)
            if (s[j].len != 0 && (i < 0 || s[j].len > s[i].len))
                i = j;
        if (i < 0)
            break;
        larger(&s[i].t, &s[i].in);
        s[i].len = 0;
        k = -1;
        for (j = 0; j < n; j++)
            if (s[j].len != 0 && (k < 0 || s[j].len > s[k].len) &&
                du_within(s[i].path, s[j].path))
                k = j;
        add(k < 0 ? &t : &s[k].in, &s[i].t);
    }
    fmt_size(size, w->o->apparent ? t.bytes : t.alloc, w->o->unit);
    put(w->out, size, "  total\n", NULL);
}

int du_run(const struct options *o, int argc, char **argv,
           const struct du_ops *ops, FILE *out, FILE *err)
{
    static char dot[] = ".";
    static char *here[2] = { NULL, dot };
    unsigned long clusters[26];
    struct walk w;
    struct seen *s = NULL;
    int i, n = 0, operands = 0;

    w.o = o;
    w.ops = ops;
    w.out = out;
    w.err = err;
    w.rc = RC_OK;
    memset(clusters, 0, sizeof clusters);

    for (i = 1; i < argc; i++)
        if (argv[i] != NULL)
            operands++;
    if (operands == 0) {
        argv = here;
        argc = 2;
        operands = 1;
    }
    if (o->total) {
        s = (struct seen *)malloc(sizeof *s * (unsigned)operands);
        if (s == NULL) {
            fputs("du: out of memory\n", err);
            return RC_FATAL;
        }
    }

    for (i = 1; i < argc; i++) {
        if (argv[i] == NULL)
            continue;
        w.arg = argv[i];
        if (s == NULL) {
            struct tot t;
            operand(&w, clusters, &t);
            continue;
        }
        s[n].path = NULL;
        s[n].len = 0;
        s[n].in.alloc = s[n].in.bytes = 0;
        if (operand(&w, clusters, &s[n].t) == 0) {
            s[n].path = (char *)malloc(strlen(path) + 1);
            if (s[n].path == NULL) {
                fputs("du: out of memory\n", err);
                return RC_FATAL;
            }
            strcpy(s[n].path, path);
            s[n].len = (unsigned)strlen(path);
        }
        n++;
    }
    if (s != NULL)
        grand_total(&w, s, n);

    if (fflush(out) != 0 || ferror(out)) {
        fputs("du: write error\n", err);
        return RC_FATAL;
    }
    return w.rc;
}
