# Build du.exe for 16-bit MS-DOS with Open Watcom and libc16.
#   make             fetch the pinned libc16 release into build/libc16,
#                    then build du.exe
#   make LIBC16_ROOT=../libc16
#                    use a libc16 checkout built with its make
#   make test        host unit tests, then DOS tests under DOSBox-X
#   make test-sanitize
#                    host unit tests under ASan and UBSan
#   make test-grdos  DOS tests on GR-DOS itself, booted in QEMU
#
# du.exe is compiled and linked against libc16 only (its ABI is in
# libc16's docs/ABI.md), with the Open Watcom toolchain libc16 was built
# with: the libc16 tree's tools/fetch-watcom fetches it into build/tools.

LIBC16_ROOT ?= build/libc16
# A release tree, or a checkout, whose make stages the same layout in
# build/stage.
LIBC16_DIR  := $(if $(wildcard $(LIBC16_ROOT)/build/stage/VERSION),$(LIBC16_ROOT)/build/stage,$(LIBC16_ROOT))
LIBC16      := $(LIBC16_DIR)/lib/LIBC16.LIB
TOOLS_ENV   := build/tools.env
WATCOM_ENV   = . ./$(TOOLS_ENV) && PATH=$$WATCOM/binl64:$$PATH

VERSION := $(shell cat VERSION)

CC     = wcc
CFLAGS = -q -zq -zl -zld -x -ms -0 -os -s -bt=dos -wx -we \
         -I$(LIBC16_DIR)/include '-DVERSION="$(VERSION)"'

# C99 for unsigned long long, which the 64-bit totals need
HOSTCC     ?= cc
HOSTCFLAGS ?= -std=c99 -pedantic -Wall -Wextra -Werror -O2

# The host unit tests again, with AddressSanitizer and
# UndefinedBehaviorSanitizer (make test-sanitize), in a directory of
# their own: nothing sanitized is ever linked into the ordinary tests,
# and nothing of the host's goes into du.exe at all.  Any error ends
# the test at once with a nonzero status.  Leaks are not looked for: du
# keeps its list of operands until it exits, when DOS frees it.
SANCC    ?= $(HOSTCC)
SANITIZE  = -fsanitize=address,undefined
SANFLAGS ?= -std=c99 -pedantic -Wall -Wextra -Werror -O1 -g \
            -fno-omit-frame-pointer $(SANITIZE) -fno-sanitize-recover=all
SANDIR    = build/sanitize
SANCONFIG = $(SANDIR)/config
SANENV    = ASAN_OPTIONS=detect_leaks=0:abort_on_error=0 \
            UBSAN_OPTIONS=print_stacktrace=1

SRCS = src/main.c src/du.c src/options.c src/format.c src/dosfs.c src/out.c
HDRS = src/du.h src/options.h src/format.h src/dosfs.h src/out.h

OBJS = $(patsubst src/%.c,build/dos/%.obj,$(SRCS))

UNITS = test_format test_options test_du
UNIT  = $(addprefix build/,$(UNITS))

du.exe: $(OBJS) $(LIBC16) $(TOOLS_ENV)
	$(WATCOM_ENV) && wlink option quiet, nodefaultlibs, map=build/du.map \
	  format dos name $@ $(foreach o,$(OBJS),file $(o)) library $(LIBC16)

build/dos/%.obj: src/%.c $(HDRS) VERSION $(LIBC16) $(TOOLS_ENV)
	@mkdir -p build/dos
	$(WATCOM_ENV) && $(CC) $(CFLAGS) -fo=$@ $<

# The pinned libc16 release (scripts/fetch-libc16). A LIBC16_ROOT given
# on the command line must already be built.
ifeq ($(LIBC16_ROOT),build/libc16)
$(LIBC16): scripts/fetch-libc16
	scripts/fetch-libc16 $(LIBC16_ROOT)
endif

# The Open Watcom snapshot libc16 names, as shell assignments.
$(TOOLS_ENV): $(LIBC16)
	mkdir -p build
	watcom=$$(sh $(LIBC16_DIR)/tools/fetch-watcom $(CURDIR)/build/tools) \
	  && printf 'WATCOM=%s\nexport WATCOM\n' "$$watcom" > $@

# The host unit tests: each is its test and the sources it tests.
test_format_SRCS  = tests/test_format.c src/format.c
test_options_SRCS = tests/test_options.c src/options.c src/out.c
test_du_SRCS      = tests/test_du.c src/du.c src/options.c src/format.c \
                    src/out.c

define unit_rules
build/$(1): $$($(1)_SRCS) tests/unit.h $$(HDRS)
	@mkdir -p build
	$$(HOSTCC) $$(HOSTCFLAGS) -Isrc -o $$@ $$($(1)_SRCS)

$$(SANDIR)/$(1): $$($(1)_SRCS) tests/unit.h $$(HDRS) $$(SANCONFIG)
	@mkdir -p $$(SANDIR)
	$$(SANCC) $$(SANFLAGS) -Isrc -o $$@ $$($(1)_SRCS)
endef
$(foreach t,$(UNITS),$(eval $(call unit_rules,$(t))))

unit: $(UNIT)
	@for t in $(UNIT); do echo "$$t"; ./$$t || exit 1; done

# The compiler and flags the sanitized programs are built with.  This
# rule always runs, and writes the file only when they have changed, so
# that make test-sanitize SANCC=clang after a build with GCC builds
# everything in $(SANDIR) again, and nothing else.
$(SANCONFIG): export SANCONFIG_NOW := $(SANCC) $(SANFLAGS)
$(SANCONFIG): FORCE
	@mkdir -p $(SANDIR)
	@printf '%s\n' "$$SANCONFIG_NOW" | cmp -s - $@ \
	  || printf '%s\n' "$$SANCONFIG_NOW" > $@

FORCE:

# tests/sanprobe.c says whether the sanitizers work here: built like
# the tests, it must run, and must be stopped at an overflow of each
# kind.  Without that, passing tests would say nothing.
$(SANDIR)/sanprobe: tests/sanprobe.c $(SANCONFIG)
	@mkdir -p $(SANDIR)
	@$(SANCC) $(SANFLAGS) -o $@ tests/sanprobe.c 2>$(SANDIR)/sanprobe.log || { \
	  echo "test-sanitize: $(SANCC) cannot build with $(SANITIZE):" >&2; \
	  sed 's/^/  /' $(SANDIR)/sanprobe.log >&2; \
	  echo "test-sanitize: it needs GCC or Clang with their ASan and UBSan" >&2; \
	  echo "  runtimes (libasan and libubsan, or compiler-rt); choose the" >&2; \
	  echo "  compiler with SANCC=, as in: make test-sanitize SANCC=clang" >&2; \
	  exit 2; }

sanitize-probe: $(SANDIR)/sanprobe
	@$(SANENV) $(SANDIR)/sanprobe || { \
	  echo "test-sanitize: a program built with $(SANITIZE) does not run" >&2; \
	  exit 2; }
	@for k in address undefined; do \
	  if $(SANENV) $(SANDIR)/sanprobe $$k >/dev/null 2>&1; then \
	    echo "test-sanitize: $(SANCC) -fsanitize=$$k does not stop an error:" >&2; \
	    echo "  the tests would pass without being checked" >&2; \
	    exit 2; \
	  fi; \
	done

test-sanitize: sanitize-probe $(addprefix $(SANDIR)/,$(UNITS))
	@for t in $(addprefix $(SANDIR)/,$(UNITS)); do \
	  echo "$$t"; $(SANENV) ./$$t || exit 1; \
	done
	@echo "test-sanitize: the host tests pass under ASan and UBSan"

# DOS test of the critical-error handling in src/dosfs.c
build/int24.exe: build/dos/int24.obj build/dos/dosfs.obj $(LIBC16) $(TOOLS_ENV)
	$(WATCOM_ENV) && wlink option quiet, nodefaultlibs format dos name $@ \
	  file build/dos/int24.obj file build/dos/dosfs.obj library $(LIBC16)

build/dos/int24.obj: tests/int24.c $(HDRS) $(LIBC16) $(TOOLS_ENV)
	@mkdir -p build/dos
	$(WATCOM_ENV) && $(CC) $(CFLAGS) -Isrc -fo=$@ tests/int24.c

# DOS measurement of du's stack use (docs/STACK.md): du's objects with
# the main of tests/stack.c and a stack big enough to measure a run
# that would overflow du's.
STACK_BYTES = 8192

build/dustack.exe: build/dos/stack.obj $(filter-out build/dos/main.obj,$(OBJS)) \
		$(LIBC16) $(TOOLS_ENV)
	$(WATCOM_ENV) && wlink option quiet, nodefaultlibs, stack=$(STACK_BYTES) \
	  format dos name $@ \
	  $(foreach o,$(filter %.obj,$^),file $(o)) library $(LIBC16)

build/dos/stack.obj: tests/stack.c $(HDRS) $(LIBC16) $(TOOLS_ENV)
	@mkdir -p build/dos
	$(WATCOM_ENV) && $(CC) $(CFLAGS) -Isrc -DSTACK_BYTES=$(STACK_BYTES) \
	  -fo=$@ tests/stack.c

DOSEXES = du.exe build/int24.exe build/dustack.exe

dostest: $(DOSEXES)
	sh tests/run.sh $(addprefix $(CURDIR)/,$(DOSEXES))

test: unit dostest

# Not part of make test: it downloads a GR-DOS release and needs QEMU.
test-grdos: $(DOSEXES)
	sh tests/grdos.sh $(addprefix $(CURDIR)/,$(DOSEXES))

# Keeps the fetched libc16, Open Watcom and GR-DOS (build/libc16,
# build/tools, build/grdos).
clean:
	rm -rf *.o *.obj *.err du.exe \
	  $(filter-out build/libc16 build/libc16.zip build/tools build/grdos,$(wildcard build/*))

.PHONY: unit dostest test test-grdos test-sanitize sanitize-probe clean
