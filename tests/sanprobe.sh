#!/bin/sh
# Check for make test-sanitize that the sanitizers are at work in
# tests/sanprobe.c, built with the tests' compiler and flags.
#
#   sh tests/sanprobe.sh PROBE
#
# The probe must run, and each of its errors must be stopped by the
# sanitizer it is meant for: an unsuccessful exit alone is not enough,
# since a crash or a runtime that cannot start gives one too, so the
# report must name the error.  Exits 0 if so, else 2 with the reason and
# what the probe printed.

probe=$1
log=${probe}.out

# the report's first lines are all that is read: resolving the stack's
# addresses to names can take Clang's runtime many seconds
ASAN_OPTIONS=${ASAN_OPTIONS:+$ASAN_OPTIONS:}symbolize=0
UBSAN_OPTIONS=${UBSAN_OPTIONS:+$UBSAN_OPTIONS:}symbolize=0
export ASAN_OPTIONS UBSAN_OPTIONS

fail() {
    echo "test-sanitize: $*" >&2
    exit 2
}

# stopped ARGUMENT REPORT: does the probe, run with ARGUMENT, exit
# unsuccessfully with REPORT in what it prints?
stopped() {
    if "$probe" "$1" > "$log" 2>&1; then
        return 1
    fi
    grep -q -e "$2" "$log"
}

# check ARGUMENT SANITIZER REPORT
check() {
    stopped "$1" "$3" && return
    echo "test-sanitize: $2 did not stop the probe's error: it should" >&2
    echo "  fail and report '$3'." >&2
    echo "  The tests would pass without being checked.  sanprobe $1 printed:" >&2
    sed 's/^/    /' "$log" >&2
    exit 2
}

address='AddressSanitizer: heap-use-after-free'
undefined='runtime error: signed integer overflow'

"$probe" || fail "a program built with the sanitizers does not run"
check address AddressSanitizer "$address"
check undefined UndefinedBehaviorSanitizer "$undefined"

# and the check itself: a failure that is not the error looked for,
# whether a plain abort or the other sanitizer's report, is not taken
# for it
for other in abort undefined; do
    if stopped $other "$address"; then
        fail "the probe check takes 'sanprobe $other' for a use after free"
    fi
done
if stopped address "$undefined"; then
    fail "the probe check takes 'sanprobe address' for an overflow"
fi
rm -f "$log"
