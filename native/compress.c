// Response compression, over libdeflate. A worker compresses one body at a time and keeps its
// compressor.
#include <libdeflate.h>
#include <stdint.h>
#include <stdlib.h>

// On a 7 KB JSON body, level 5 is 10% smaller and takes half as much time again.
#define GZIP_LEVEL 1

// The compressed length, or 0 when the result does not fit in `out`.
int64_t akhal_gzip(const uint8_t *in, size_t len, uint8_t *out, size_t cap) {
    static struct libdeflate_compressor *c;
    if (!c && !(c = libdeflate_alloc_compressor(GZIP_LEVEL))) return 0;
    return (int64_t)libdeflate_gzip_compress(c, in, len, out, cap);
}

// Inflating a request body. The caller's `cap` is the most the result may be, so a body that
// inflates to gigabytes costs the room the caller was willing to give it and no more.
//
// Returns the inflated length, -1 when the stream is not one, or -2 when it wants past `cap`.
int64_t akhal_inflate(int64_t zlib, const uint8_t *in, size_t len, uint8_t *out, size_t cap) {
    static struct libdeflate_decompressor *d;
    if (!d && !(d = libdeflate_alloc_decompressor())) return -1;
    size_t got = 0;
    enum libdeflate_result r = zlib
        ? libdeflate_zlib_decompress(d, in, len, out, cap, &got)
        : libdeflate_gzip_decompress(d, in, len, out, cap, &got);
    if (r == LIBDEFLATE_INSUFFICIENT_SPACE) return -2;
    if (r != LIBDEFLATE_SUCCESS) return -1;
    return (int64_t)got;
}
