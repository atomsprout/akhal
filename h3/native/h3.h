// What the package `akhal_h3` does for the server, so that an application without HTTP/3 needs none of
// the libraries behind it. `akhal_h3_register` puts it in place before `serve`.
//
// A package gets no file of another one, so `native/h3.h` and `h3/native/h3.h` are the same file twice.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct akhal_h3 {
    // In the supervisor, once: reads the certificate.
    bool (*load)(const char *cert, const char *key);
    // In the supervisor, for each worker: a UDP socket, or -1.
    int (*bind)(const char *host, uint16_t port);
    // In the worker: puts the socket and a clock in `epoll`, both with `tag`.
    bool (*start)(int fd, int epoll, void *tag, size_t max_body, size_t max_held, int64_t request_ms, int64_t idle_ms);
    // `epoll` said that one of them is ready.
    void (*ready)(void);
    // The number of the next request that is whole, and its length written as HTTP/1.1; 0 when there is none.
    uint64_t (*next)(size_t *len);
    void (*take)(uint64_t number, uint8_t *out);
    // Answers with header lines, which it may change, and a body, or the start of one if `more` follows.
    void (*answer)(uint64_t number, int code, uint8_t *lines, size_t n, const uint8_t *body, size_t len, bool bodiless, bool more);
    void (*write)(uint64_t number, const uint8_t *body, size_t len, bool more);
    // Bytes of the answer not sent yet, or UINT64_MAX when nobody is there for it any more.
    uint64_t (*ahead)(uint64_t number);
    // Sends everything said since the last one.
    void (*flush)(void);
    // Once a second.
    void (*tick)(void);
};

// With `sizeof(struct akhal_h3)`: a package of another version than the core's is not taken.
void akhal_h3_register(const struct akhal_h3 *h3, size_t size);
