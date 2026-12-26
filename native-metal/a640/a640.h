#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque, single-threaded session. Calls return 0 or a negative error.
 * One submit at a time; finish before submitting again. Both pixel buffers
 * are tightly packed in the selected storage order. Clears take logical RGBA.
 * Pointers must be live, correctly aligned and disjoint for the whole call. */
typedef struct A640Session A640Session;
enum { A640_RGBA8 = 1, A640_BGRA8 = 2 };
enum { A640_INVALID = -1, A640_TRANSPORT = -2, A640_ENCODING = -3,
       A640_BUSY = -4, A640_LOST = -5, A640_IDLE = -6, A640_PLAN = -7 };
int32_t a640_open(uint32_t format, uint32_t width, uint32_t height,
                  uint32_t src_stride, uint32_t dst_stride, A640Session **out);
int32_t a640_copy(A640Session *, const uint8_t *pixels, size_t length, uint64_t *ticket);
int32_t a640_clear(A640Session *, const uint8_t rgba[4], uint64_t *ticket);
int32_t a640_clear_pass(A640Session *, const float rgba[4], uint64_t *ticket);
int32_t a640_finish(A640Session *, uint64_t timeout_ns, uint8_t *pixels, size_t length);
void a640_close(A640Session *);

#ifdef __cplusplus
}
#endif
