/* Standalone consumer of the installed C ABI; the build never runs it on iOS. */
#include "a640.h"
#include <stdio.h>
#include <string.h>

int a640_check_pixels(void) {
    A640Session *s = NULL;
    uint8_t in[32 * 16 * 4], out[sizeof(in)] = {0};
    const uint8_t clear[4] = {7, 139, 253, 0}, bgra[4] = {253, 139, 7, 0};
    const float pass[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    const uint8_t quantized[4] = {191, 128, 64, 255};
    for (size_t i = 0; i < sizeof(in); ++i) in[i] = (uint8_t)(i ^ (i >> 8));
    int rc = a640_open(A640_BGRA8, 32, 16, 256, 320, &s);
    if (rc) return rc;
    uint64_t ticket = 0;
    for (int op = 0; op < 3; ++op) {
        rc = op == 0 ? a640_clear(s, clear, &ticket) : op == 1 ? a640_clear_pass(s, pass, &ticket)
                                                           : a640_copy(s, in, sizeof(in), &ticket);
        if (rc) break;
        if (!ticket) { rc = A640_LOST; break; }
        rc = a640_finish(s, 500000000, out, sizeof(out));
        if (rc) break;
        for (size_t i = 0; i < sizeof(out); i += 4) {
            if (memcmp(out + i, op == 0 ? bgra : op == 1 ? quantized : in + i, 4)) {
                rc = -8;
                break;
            }
        }
        if (rc) break;
    }
    a640_close(s);
    return rc;
}

#ifndef A640_HOST_REPLAY
int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], "--check-pixels")) {
        puts("A640 linear blit diagnostic; explicit --check-pixels required");
        return 2;
    }
    int rc = a640_check_pixels();
    printf("A640 BGRA8 clear/pass/copy: %s (%d)\n", rc ? "FAILED" : "PASS", rc);
    return rc != 0;
}
#endif
