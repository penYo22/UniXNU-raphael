/* Compare two local, headerless IMX586 mode 1 DMA buffers. No device I/O. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { WIDTH = 4000, HEIGHT = 3000, ROW = WIDTH / 4 * 5, MAX_STRIDE = 8192 };

struct stats {
    unsigned min, max;
    uint64_t sum;
};

static unsigned pixel(const uint8_t *group, unsigned i, struct stats *s) {
    unsigned value = ((unsigned)group[i] << 2) | ((group[4] >> (2 * i)) & 3u);
    if (value < s->min) s->min = value;
    if (value > s->max) s->max = value;
    s->sum += value;
    return value;
}

static int compare(FILE *a, FILE *b, size_t stride) {
    uint8_t rows[2][MAX_STRIDE];
    struct stats stats[2] = {{1023, 0, 0}, {1023, 0, 0}};
    unsigned changed = 0, changed_rows = 0;
    for (unsigned y = 0; y < HEIGHT; ++y) {
        if (fread(rows[0], 1, stride, a) != stride || fread(rows[1], 1, stride, b) != stride) return 3;
        unsigned before = changed;
        for (unsigned x = 0; x < ROW; x += 5) {
            for (unsigned i = 0; i < 4; ++i) {
                unsigned p = pixel(rows[0] + x, i, &stats[0]);
                unsigned q = pixel(rows[1] + x, i, &stats[1]);
                changed += p != q;
            }
        }
        changed_rows += changed != before;
    }
    if (fgetc(a) != EOF || fgetc(b) != EOF || ferror(a) || ferror(b)) return 3;
    for (unsigned i = 0; i < 2; ++i) {
        printf("buffer=%u min=%u max=%u mean=%.3f\n", i, stats[i].min, stats[i].max,
               (double)stats[i].sum / (WIDTH * HEIGHT));
    }
    printf("changed_pixels=%u changed_rows=%u\n", changed, changed_rows);
    if (stats[0].min == stats[0].max || stats[1].min == stats[1].max) return 4;
    return changed ? 0 : 5;
}

static FILE *open_frame(const char *path, size_t stride) {
    struct stat st;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return NULL;
    FILE *f = NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size == (off_t)(stride * HEIGHT))
        f = fdopen(fd, "rb");
    if (!f) close(fd);
    return f;
}

int main(int argc, char **argv) {
    /* Both streams use VC0. DT 0x34 is auxiliary data, not a picture. */
    if (argc != 6 || strcmp(argv[1], "0") || strcmp(argv[2], "0x2b") ||
        strlen(argv[3]) != 4 || strspn(argv[3], "0123456789") != 4) {
        fputs("usage: camera-raw10 0 0x2b STRIDE FIRST.raw SECOND.raw\n", stderr);
        return 2;
    }
    size_t stride = strtoul(argv[3], NULL, 10);
    if (stride < ROW || stride > MAX_STRIDE) return 2;
    FILE *a = open_frame(argv[4], stride);
    FILE *b = open_frame(argv[5], stride);
    int result = a && b ? compare(a, b, stride) : 3;
    if (a) fclose(a);
    if (b) fclose(b);
    if (result == 3) fputs("expected two complete 4000x3000 RAW10 buffers\n", stderr);
    return result;
}
