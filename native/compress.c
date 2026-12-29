// Response compression, over Google's brotli and zlib. A worker compresses one body at a time, so
// both keep their memory between calls.
#include <brotli/encode.h>
#include <stdint.h>
#include <stdlib.h>
#include <zlib.h>

// Settings for bodies made per request: past these, time grows much faster than size shrinks.
#define BROTLI_QUALITY 3
#define BROTLI_WINDOW 18
#define GZIP_LEVEL 5

#define ARENA (4u << 20)
static uint8_t *arena;
static size_t used;

static void *take(void *ctx, size_t n) {
    (void)ctx;
    n = (n + 63) & ~(size_t)63;
    if (!arena || n > ARENA - used) return malloc(n);
    used += n;
    return arena + used - n;
}

static void give(void *ctx, void *p) {
    (void)ctx;
    if (!arena || (uint8_t *)p < arena || (uint8_t *)p >= arena + ARENA) free(p);
}

static int64_t brotli(const uint8_t *in, size_t len, uint8_t *out, size_t cap) {
    if (!arena) arena = aligned_alloc(64, ARENA);
    used = 0;
    BrotliEncoderState *s = BrotliEncoderCreateInstance(take, give, NULL);
    if (!s) return 0;
    BrotliEncoderSetParameter(s, BROTLI_PARAM_QUALITY, BROTLI_QUALITY);
    BrotliEncoderSetParameter(s, BROTLI_PARAM_LGWIN, BROTLI_WINDOW);
    BrotliEncoderSetParameter(s, BROTLI_PARAM_MODE, BROTLI_MODE_TEXT);
    BrotliEncoderSetParameter(s, BROTLI_PARAM_SIZE_HINT, len < UINT32_MAX ? (uint32_t)len : UINT32_MAX);
    size_t left = cap;
    int ok = BrotliEncoderCompressStream(s, BROTLI_OPERATION_FINISH, &len, &in, &left, &out, NULL) && BrotliEncoderIsFinished(s);
    BrotliEncoderDestroyInstance(s);
    return ok ? (int64_t)(cap - left) : 0;
}

static int64_t gzip(const uint8_t *in, size_t len, uint8_t *out, size_t cap) {
    static z_stream z;
    static int ready;
    if (len > UINT32_MAX || cap > UINT32_MAX) return 0;
    if (!ready) {
        if (deflateInit2(&z, GZIP_LEVEL, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) return 0;
        ready = 1;
    }
    deflateReset(&z);
    z.next_in = (Bytef *)(uintptr_t)in;
    z.avail_in = (uInt)len;
    z.next_out = out;
    z.avail_out = (uInt)cap;
    return deflate(&z, Z_FINISH) == Z_STREAM_END ? (int64_t)(cap - z.avail_out) : 0;
}

// The compressed length, or 0 when the result does not fit in `out`.
int64_t akhal_compress(int32_t brotli_wanted, const uint8_t *in, size_t len, uint8_t *out, size_t cap) {
    return brotli_wanted ? brotli(in, len, out, cap) : gzip(in, len, out, cap);
}
