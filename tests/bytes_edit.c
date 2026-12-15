/* Test helper: edit a binary file in place.
 *   bytes_edit FILE set OFFSET VALUE   (OFFSET < 0 counts from the end)
 *   bytes_edit FILE truncate SIZE */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    static unsigned char buf[1 << 24];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    if (!strcmp(argv[2], "set") && argc == 5) {
        long off = strtol(argv[3], NULL, 0);
        if (off < 0) off += (long)n;
        if (off < 0 || (size_t)off >= n) return 1;
        buf[off] = (unsigned char)strtol(argv[4], NULL, 0);
    } else if (!strcmp(argv[2], "truncate")) {
        size_t m = (size_t)strtoul(argv[3], NULL, 0);
        if (m < n) n = m;
    } else {
        return 2;
    }
    f = fopen(argv[1], "wb");
    if (!f || fwrite(buf, 1, n, f) != n || fclose(f) != 0) return 1;
    return 0;
}
