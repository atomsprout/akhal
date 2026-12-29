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
