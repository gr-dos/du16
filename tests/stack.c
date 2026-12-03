/*
 * DOS measurement of du's stack use, run by tests/run.sh and
 * tests/grdos.sh (docs/STACK.md).  DUSTACK.EXE is du with another
 * main: the same objects as DU.EXE for everything else, linked with a
 * stack larger than du's, so that a run needing more than du's stack is
 * measured instead of running into _BSS.
 *
 * Before du runs, every free byte of the stack is painted with a value
 * that depends on its address; afterwards the lowest byte that changed
 * is the high-water mark.  It is written after du's report as
 *
 *     stack N
 *
 * N being the bytes between that byte and the top of the stack: what
 * the startup, main, du and any interrupt handler that borrowed the
 * stack wrote, at their deepest.  "stack overflow" means even the
 * larger stack was used up.  ERRORLEVEL is du's.
 *
 * Usage: DUSTACK [+ffN] [+fnN] [du's arguments]
 *
 *   +ffN  a directory search (findfirst) of a path of N or more
 *         characters fails with a DOS error du has no name for
 *   +fnN  so does continuing a search (findnext), once a search of
 *         such a path has been started
 *
 * so that the error paths can be reached at the bottom of a deep tree,
 * where no disk error can be arranged.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dosfs.h"
#include "du.h"
#include "format.h"
#include "options.h"

/* the size DUSTACK.EXE's stack is linked with (Makefile) */
#ifndef STACK_BYTES
#error "STACK_BYTES is not defined"
#endif

/* an error du reports by number, through fmt_u64 ("DOS error 31") */
#define FAULT  31

extern char __cdecl __libc16_stack_top[];

static unsigned getsp(void);
#pragma aux getsp = "mov ax,sp" __value [__ax];

static unsigned ff_len, fn_len, last_len;

static unsigned fault_findfirst(const char *path, unsigned attr, du_find *f)
{
    last_len = (unsigned)strlen(path);
    if (ff_len != 0 && last_len >= ff_len)
        return FAULT;
    return dos_findfirst(path, attr, f);
}

static unsigned fault_findnext(du_find *f)
{
    if (fn_len != 0 && last_len >= fn_len)
        return FAULT;
    return dos_findnext(f);
}

static const struct du_ops dos_ops = {
    dos_current_drive,
    dos_cluster_size,
    dos_fullpath,
    dos_findfirst,
    dos_findnext
};

/* Each failing call goes through one more function than in du, so the
 * measurement is a few bytes over, never under. */
static const struct du_ops fault_ops = {
    dos_current_drive,
    dos_cluster_size,
    dos_fullpath,
    fault_findfirst,
    fault_findnext
};

#define BOTTOM  (__libc16_stack_top - STACK_BYTES)

static char paint_of(const char *p)
{
    return (char)((unsigned)p ^ 0xa5);
}

/* Paints the stack below this function's frame. */
static void paint(void)
{
    char *p, *sp = (char *)getsp();

    for (p = BOTTOM; p < sp; p++)
        *p = paint_of(p);
}

/* The bytes from the lowest one written to the top of the stack. */
static unsigned used(void)
{
    const char *p = BOTTOM;

    while (p < __libc16_stack_top && *p == paint_of(p))
        p++;
    return (unsigned)(__libc16_stack_top - p);
}

int main(int argc, char **argv)
{
    struct options o;
    const struct du_ops *ops = &dos_ops;
    unsigned n;
    int rc;
    char buf[24];

    for (; argc > 1 && argv[1][0] == '+'; argc--, argv++) {
        n = (unsigned)atoi(argv[1] + 3);
        if (argv[1][1] == 'f' && argv[1][2] == 'f')
            ff_len = n;
        else if (argv[1][1] == 'f' && argv[1][2] == 'n')
            fn_len = n;
        else
            return RC_FATAL;
        ops = &fault_ops;
    }
    paint();
    if (parse_options(argc, argv, &o, stderr) != OPT_RUN)
        return RC_FATAL;
    rc = du_run(&o, argc, argv, ops, stdout, stderr);
    n = used();
    if (n >= STACK_BYTES) {
        fputs("stack overflow\n", stdout);
        return RC_FATAL;
    }
    fmt_u64(buf, n);
    fputs("stack ", stdout);
    fputs(buf, stdout);
    fputs("\n", stdout);
    return rc;
}
