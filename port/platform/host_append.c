/* Appending to a file (the call trace, port/platform/calltrace.c); truncate starts it afresh. */
#include <stdio.h>

int host_append_file(const char *path, const void *data, unsigned size, int truncate) {
    FILE *f = fopen(path, truncate ? "wb" : "ab");
    size_t n;
    if (!f) return -1;
    n = fwrite(data, 1, size, f);
    return fclose(f) == 0 && n == size ? 0 : -1;
}
