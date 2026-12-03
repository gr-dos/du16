# du16: design

`du16` is `DU.EXE`, an 8086-compatible MS-DOS utility that reports the
disk space used by files and directory trees, in the manner of Unix
`du`. It follows the `gr-dos/*16` conventions of
[hello16](https://github.com/gr-dos/hello16) (layout 1: C only, Open
Watcom and libc16) and the structure of its sibling
[df16](https://github.com/gr-dos/df16). This document records the
decisions [issue #1](https://github.com/gr-dos/du16/issues/1) left open.
The README describes the behaviour.

## Decisions

| Question | Decision | Why |
| --- | --- | --- |
| What is counted | allocated space: each file's length rounded up to its drive's cluster size | what the file costs on the disk, which is what a disk usage report is for; matches CHKDSK |
| Apparent sizes | `-b` (bytes) and `--apparent-size`, as GNU du | lengths are useful too, and exact on any drive |
| Default unit | 1 KiB blocks, rounded up (`-k`) | Unix du's and df16's; `-h` for binary units, `-b` for bytes |
| Directories' own clusters | not counted, nor the root directory area | DOS's directory search gives a directory's size as 0, and the alternative, reading the FAT through INT 25h, fails on redirected drives and is a lot of code for a small part of the total; a deliberate, documented undercount, equal to CHKDSK's "bytes in directories" for a whole drive |
| Switches | `-a`, `-s`, `-c`, `-h`, `-k`, `-b`, `--apparent-size`, `-?`, `--help`, `--version`, `--` | the Unix ones the issue asked for, plus df16's `-k`; `-h` is human-readable as in df16, never help |
| Case | options case-insensitive, short ones groupable | as df16 |
| Output | size right-aligned in 9 columns, two spaces, path; post-order | DOS `SORT` sorts right-aligned numbers by size; fits 80 columns; post-order is Unix du's |
| Paths shown | the operand as typed, then the DOS names below it | as Unix du; scripts get back what they gave |
| No operand | `.` | as Unix du |
| Wildcards | expanded by du in an operand's last name, with DOS's own search; each match is an operand; no match is ERRORLEVEL 1; a wildcard in a directory name is a usage error | Unix shells expand them, DOS's does not, so `DU *.*` has to work in the program; see "Wildcard operands" |
| Multiple and overlapping operands | each reported in full, in order; `-c` counts an operand inside another, or repeated, once | the report is per operand, the grand total is of the union, as GNU du's would be |
| Grand total after a partial read | a lower bound, never double-counted: an operand counts for the larger of its own total and the sum of the operands inside it | see "Grand totals" |
| Errors | reported on stderr with the path, rest still processed, ERRORLEVEL 1 | an incomplete total must not look complete; scripts see ERRORLEVEL |
| Exit statuses | 0 ok, 1 something not read, 2 usage or write error | df16's and crcsum16's convention |
| Arithmetic | 64-bit totals; per-file rounding without `size + cluster - 1` | no overflow for anything DOS can store |
| Path length | 128 bytes, checked before every copy into the path | DOS's own paths are 64 characters; 128 covers anything a DOS can search, and bounds depth |
| Depth | at most 62 levels (from the path limit); the walk is a loop, with a static search record and running total per level | a looping, damaged directory tree cannot run forever, and the depth of a tree costs no stack: measured, about 650 bytes of the 2 KiB are used ([STACK.md](STACK.md)) |
| Critical errors | Fail during each disk-reading DOS call, previous handler back after | as df16: unattended runs never stop at `Abort, Retry, Fail?` |

## Structure

The DOS calls are behind a small interface, `struct du_ops` in
`src/du.h`: the current drive, a drive's cluster size (INT 21h AH=36h),
`_fullpath`, and the directory search (`_dos_findfirst` and
`_dos_findnext`). `src/dosfs.c` implements it for DOS; the host tests
(`tests/test_du.c`) implement it as a mock disk with DOS's rules, so
the walk, the totals, the messages and the exit statuses are tested
without an emulator.

The walk (`walk` in `src/du.c`) is a loop, not a recursion. It keeps
the absolute path in one static 128-byte buffer, and one DOS search
record, running total and path length per level in static arrays, so
the stack it needs does not depend on the depth of the tree
([STACK.md](STACK.md)). A directory is searched
with `*.*` and hidden, system and directory attributes; entries with
the volume-label attribute (which includes long-name entries) and `.`
and `..` are skipped. Its line is written after its contents.

Each operand is resolved with `_fullpath`; a root is a directory, and
anything else is looked up with a directory search for the path
itself, which says whether it is a file or a directory and gives a
file's length. Cluster sizes are asked for once per drive.

## Wildcard operands

[Issue #6](https://github.com/gr-dos/du16/issues/6). `COMMAND.COM`
hands `*.EXE` to the program as it is, so du expands it (`expand` in
`src/du.c`).

- **DOS does the matching.** The operand is made absolute with
  `_fullpath`, which only rewrites text and leaves the pattern alone,
  and given to the directory search (INT 21h AH=4Eh/4Fh) with the same
  attributes a walk asks for. du has no matcher of its own, so what
  matches is exactly what DOS says: `*.*` everything, `*` only names
  without an extension, `?` also the end of a shorter name. That is
  less convenient than a Unix shell's `*`, but it is what `DIR` and
  every other DOS program do with a full pattern, and it cannot
  disagree with the DOS it runs on. The GR-DOS tests check these cases
  on MS-DOS 4.00's kernel.
- **Each match is an operand.** A file gets its line and a directory
  is walked, exactly as if it had been typed; the pattern plays no part
  below a match. The name shown is the operand's text up to the
  pattern, then the matched name, so relative and drive-relative
  patterns give relative names.
- **The search is not disturbed by the walk.** DOS keeps the whole
  state of a search in the 43-byte record the program gives it, and
  libc16 points DOS at that record for each call. The search for
  matches has a static record of its own, apart from the walk's
  per-level ones, so walking a matched directory, however deep, leaves
  it where it was. This is the mechanism the walk already relies on
  between its own levels.
- **Nothing is kept of a match.** Matches are reported as they are
  found, so there is no expanded argument list and no limit on their
  number. The exception is `-c`, which needs to know which operands
  overlap: it keeps a record for each operand read, matches included,
  allocated one at a time (38 bytes and the path). Out of memory there
  is a fatal error, not a wrong total.
- **One operand keeps nothing, even with `-c`.** When the command line
  has a single operand there is nothing for it to overlap: the matches
  of its pattern are different entries of one directory. Their totals
  are added up as they are reported, with no record, no sorting and no
  comparing, so `DU -SC *.*` takes the same memory in a directory of
  ten entries or ten thousand. The unit tests count du's allocations
  on a 300-entry directory: none.
- **`-c` with more operands compares few paths.** The records are
  linked longest path first as they are made, so the total is one pass.
  Matches of one pattern carry their operand's number and are not
  compared with each other, and paths are compared from the end, where
  the entries of one directory differ. The list is still walked for
  each record, when it is made and when it is totalled, which is
  quadratic in the number of matches; memory runs out long before that
  is slow.
- **Errors.** A pattern that matches nothing (also one that matches
  only a volume label, or `.` and `..` in an empty directory) is
  reported by name, `no match`, with ERRORLEVEL 1. A missing directory
  is `no such file or directory`, and a DOS error in the search names
  the pattern; what was matched before it is reported. A match whose
  path would not fit in 128 bytes is reported and passed over.
- **Only the last name.** `C:\*\SAVE` would need du to search each
  level itself and keep a search open per level of pattern. It is
  refused as a usage error, by name, before anything is read, rather
  than handed to DOS, which would fail it as a path not found.

## Arithmetic

A file's allocation is `(size / cluster + (size % cluster != 0)) *
cluster`, with `size` 32-bit and the result 64-bit, so a file of
4 GiB - 1 in 32 KiB clusters is 4 GiB exactly. Totals are
`unsigned long long` (Open Watcom implements it on the 8086 with
helper routines). KiB and human-readable values are rounded up from
the total, not per file.

## Grand totals

`-c` prints the space in the union of the operands. du keeps, for each
operand, its full path and its total, and nothing about single files,
so the union is worked out from containment of paths: an operand inside
another (or the same as an earlier one) is already in the outer one's
total.

That is exact when every walk is complete. When the outer operand's
walk failed in part, its total lacks some files, and an operand inside
it, walked by itself, may have counted files the outer walk missed
([issue #4](https://github.com/gr-dos/du16/issues/4)). The files the
two walks counted may be the same, disjoint, or anything between: with
`du -sc C:\TREE C:\TREE\CHILD`, a failure in `C:\TREE` before `CHILD`
leaves them disjoint, and one after `CHILD` leaves `CHILD` wholly inside
the partial total. du cannot tell these apart afterwards, so:

- An operand's **value** is the larger of its own total and the sum of
  the values of the operands directly inside it. (Those are disjoint
  from each other, so their sum counts nothing twice.)
- The grand total is the sum of the values of the operands that are
  inside no other.
- Allocated space and file lengths are each taken this way.

Both candidates are on the disk and within the operand, so the value is
a lower bound of what the operand holds, and the best one that can be
had from the totals alone. For a complete walk it is the operand's own
total, so nothing changes when there are no errors, and the result does
not depend on the order of the operands. Operands that were not found
are left out. ERRORLEVEL 1 and the diagnostics say that the total is
not exact.

The exact union would need du to know, during the outer walk, how much
it counted inside each inner operand: every operand's path resolved
before the first walk, and a path comparison for each directory walked,
on every `-c` run. That was judged not worth its cost on an 8088 for a
total that is already marked incomplete. Per-file tracking is out of
the question in the memory du has.

`grand_total` in `src/du.c` takes the operands longest path first, so
each is finished before the operand around it, and adds each to the
nearest operand around it: a loop, with 18 more bytes of heap for each
operand and no more path comparisons than before.

## Repository

As hello16: GitHub Actions `ci.yml` runs `make test-sanitize`, builds,
and runs `make test` and `make test-grdos` on every pull request and
push to `main`, and checks
that a rebuild gives the same `du.exe`; its job, `test`, is the required
check. `release.yml` releases when `VERSION` names an untagged version
(see the README).

Branch protection on `main`, as on hello16 (checked with
`gh api repos/gr-dos/hello16/branches/main/protection`):

- a pull request is required before merging (no approving review
  needed),
- the `test` status check from GitHub Actions (app 15368) must pass,
- administrators are included (`enforce_admins`),
- force pushes and deletion are not allowed.

It is not in the repository's files, so it is applied with:

    gh api -X PUT repos/gr-dos/du16/branches/main/protection --input - <<'EOF'
    {"required_status_checks":{"strict":false,"checks":[{"context":"test","app_id":15368}]},
     "enforce_admins":true,
     "required_pull_request_reviews":{"required_approving_review_count":0},
     "restrictions":null,"allow_force_pushes":false,"allow_deletions":false}
    EOF

and checked with `gh api repos/gr-dos/du16/branches/main/protection`.
The repository merges with merge commits only and deletes merged
branches, as hello16 does.

## GR-DOS

`help/DU.txt` is a topic for GR-DOS's `HELP` in the format of its
`help/topics` (header, then syntax, examples and notes, ASCII, lines
of at most 79 characters), attached to each release. Adding du16 to
GR-DOS (`dist16/lock`, `C:\DOS`) is a separate change to
`gr-dos/gr-dos` after a release; whether it also goes on a floppy is
decided there.

## Testing

See the README's "Tests". Two things the fixtures had to do for
MS-DOS 4.00, found while writing `tests/grdos.sh`: its IO.SYS assumes
one reserved sector on a hard disk partition, and believes the boot
sector's BPB only when the OEM name starts with `MSDOS`, `IBM` or
`OS2`, otherwise assuming a layout from the partition's size. So the
hard disk images are laid out as DOS FORMAT would (`mkfs.fat -a -R 1`,
OEM name `MSDOS5.0`). A CF card formatted on another system may meet
the same problem on GR-DOS, whatever du does.

## Future work

- Wildcards in directory names (`du C:\*\SAVE`).
- A maximum depth for the lines shown (GNU `-d`).
- Counting directories' own clusters, by reading the FAT.
- Exact FAT32 cluster sizes on DOS 7 (INT 21h AX=7303h).
