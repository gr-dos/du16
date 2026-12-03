/*
 * Probe for make test-sanitize: are AddressSanitizer and
 * UndefinedBehaviorSanitizer really at work in a program built with the
 * tests' flags?
 *
 *   sanprobe             exits 0: such a program runs here
 *   sanprobe address     reads a heap block after freeing it
 *   sanprobe undefined   overflows a signed int
 *   sanprobe abort       calls abort
 *
 * The first is an error only AddressSanitizer sees, the second only
 * UndefinedBehaviorSanitizer.  With the sanitizers each is stopped with
 * a nonzero status and a report naming the error; without them both
 * exit 0, and tests/sanprobe.sh refuses to call the tests sanitized.
 * The third fails with no sanitizer's report, which sanprobe.sh must
 * not take for one.  The values come through volatile objects so that
 * the compiler can neither see the errors nor remove them.
 */

#include <limits.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    volatile int four = 4, max = INT_MAX, sink = 0;
    char *p;
    char *volatile freed;

    if (argc < 2)
        return 0;
    if (strcmp(argv[1], "address") == 0) {
        p = (char *)malloc((size_t)four);
        if (p == NULL)
            return 0;
        memset(p, 0, (size_t)four);
        freed = p;
        free(p);
        sink = freed[four - 1];
    } else if (strcmp(argv[1], "undefined") == 0) {
        sink = max + four;
    } else if (strcmp(argv[1], "abort") == 0) {
        abort();
    }
    return sink & 0;
}
