# du16: stack use

`DU.EXE` has the 2,048-byte stack that libc16's startup and the linker
give a program by default. This is how much of it du uses, how that was
measured, and how the tests keep measuring it
([issue #3](https://github.com/gr-dos/du16/issues/3)).

## Result

| | Stack used, at most | Left of 2,048 |
| --- | --- | --- |
| DOSBox-X 2026.01.02 | 670 bytes | 1,378 bytes |
| GR-DOS 0.06 (MS-DOS 4.00's kernel) in QEMU 10.2 | 670 bytes | 1,378 bytes |

The same on the deepest tree du walks as on a flat directory: the walk
is a loop, and what it keeps for each level is static, so the depth of
a tree costs no stack. The highest run is a wildcard operand whose
match is walked to the bottom of that tree. The tests fail if any measured run leaves less
than 512 bytes.

Built with Open Watcom 2.0 (the 2026-10-01 snapshot libc16 0.21 pins),
`-ms -0 -os -s`.

## What was found

du 0.01 walked a tree by recursion, and each level took about 60 bytes
of stack (a 16-byte total, a 24-byte buffer for an error message, the
saved registers and the return address). Measured the same way, it
used **4,192 bytes** on the deepest tree it accepts, twice its stack,
and the overflow ran into its static data: on that tree `DU -A` printed
nothing at all. It needed more than 2,048 bytes from about 24 levels
down, which DOS itself can make (`C:\A\A\...` reaches about 30 levels
within DOS's 64-character paths), though real trees rarely are.

The fix is in `walk` in `src/du.c`: one loop, with each level's running
total and path length in a static array beside its DOS search record.
That costs 1,280 bytes of static data and 240 bytes of code, and no
stack: less memory than a stack large enough for the recursion would
have been.

## How it is measured

`DUSTACK.EXE` (`tests/stack.c`, `make build/dustack.exe`) is du with
another `main`. Everything else is linked from the very objects
`DU.EXE` is linked from, so the code measured is the code released.

- **Paint and watermark.** Before du runs, `main` fills the whole free
  stack, from its bottom up to the stack pointer, with a value that
  depends on each byte's address. After du returns, the lowest byte
  that no longer holds its value is the high-water mark, and
  `DUSTACK` writes `stack N` after du's report: the bytes from there
  to the top of the stack, which includes what the startup and `main`
  used before the painting.
- **A larger stack, so an overflow is seen.** `DUSTACK.EXE` is linked
  with an 8 KiB stack (`option stack=8192`). The stack a run needs does
  not depend on the stack it has, so a run that would overflow du's
  2,048 bytes is measured as needing more, instead of destroying the
  data below the stack and, with it, the measurement. If even 8 KiB
  are used up, it writes `stack overflow`.
- **Faults at the bottom.** `DUSTACK +ffN` makes a directory search of
  a path of N or more characters fail, and `+fnN` makes continuing a
  search fail once such a search has started, with a DOS error du
  reports by number. That reaches the error paths at the bottom of a
  deep tree, where no real disk error can be arranged. The failing
  calls go through one more function than in du, so those runs measure
  a few bytes over, never under.

The fixture (`fill_chain` in `tests/fixtures.sh`) is a hard disk image
with 61 one-letter directories from the root, `\A\A\...`. The 60th is
the deepest du searches: with `\*.*` its path is 126 characters, all
that fits in `DU_PATHMAX`. It holds a file, a file whose name no longer
fits, and the 61st directory, which du enters and cannot search, so
both `path too long` reports are made from the last level.

The runs, in `tests/run.sh` (DOSBox-X) and `tests/grdos.sh` (GR-DOS):

| Run | What it reaches |
| --- | --- |
| `DUSTACK -a` | a line for every file and directory, both `path too long` reports |
| `DUSTACK -abc` | byte counts and the grand total |
| `DUSTACK -ah` | human-readable sizes (64-bit division) |
| `DUSTACK +ff126 -a` | a failed search of the 60th directory |
| `DUSTACK +fn126 -a` | a search failing part way, there and in each directory above |
| `DUSTACK -sc` with a nested, an invalid and a missing operand | operand errors, the grand total |
| `DUSTACK -s B:\ C:\TREE` with B: empty (GR-DOS) | a critical error answered Fail |
| `DUSTACK -sc` with two patterns | wildcard operands: a match walked to the bottom while the search for matches is open, the grand total |
| `DU -a` | du itself, with its own stack, prints what `DUSTACK -a` printed |

Each run's ERRORLEVEL and output are checked as well, so a run that
went wrong is not taken for a small measurement. Both scripts print the
highest value:

    $ make test
    ...
    stack high-water: 670 of 2048 bytes, 1378 free

On GR-DOS the walk ends one level higher: MS-DOS 4.00 finds the 60th
directory but fails the 126-character search of it, so du reports DOS's
error there instead of its own.

## What the number means

- It is the lowest byte **written**. A function that reserves locals
  and never writes the lowest of them moves the stack pointer further
  than the watermark shows, but only at a leaf: any call it makes
  writes a return address below its whole frame. du's leaves are the
  DOS calls and the compiler's arithmetic helpers, whose own frames are
  a few bytes.
- It includes what **interrupts** wrote. DOS's entry code and hardware
  interrupt handlers (the timer, the disk controller) borrow the
  running program's stack, and whatever arrived during a run is in its
  watermark. Interrupts that did not happen to arrive at du's deepest
  point are not, which is why the tests demand a reserve of 512 bytes
  rather than only that the stack was not exhausted. The measured
  margin is more than two and a half times that.
- A byte that du happened to overwrite with its paint value would not
  be seen. For the deepest word of the deepest frame to match in both
  bytes is not impossible, and would cost two bytes of accuracy.
- The emulators are not an 8088, but the code is 8086 code (`-0`) whose
  frames do not depend on the processor; BIOS and TSR interrupt
  handlers on a real machine differ, and are what the reserve is for.

## Repeating it

    make test          # DOSBox-X: steps 43 to 49 and 64 of tests/run.sh
    make test-grdos    # GR-DOS in QEMU: steps 23 to 30 and 44 of tests/grdos.sh

or by hand, on any DOS, with `build/dustack.exe` beside the tree to be
measured:

    C:\> DUSTACK -A D:\
    ...
    stack 616

CI runs both, so a change that makes du use more stack shows in the
`stack high-water` line, and fails once less than 512 bytes are left.
