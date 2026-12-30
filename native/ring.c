// The io_uring side of the server, over liburing. One ring belongs to one worker process.
//
// Connections receive with one multishot request into buffers the kernel picks from a shared set,
// and every request made while handling a batch of events goes in with the call that waits for
// the next batch.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
// Blood builds a downloaded package's C without inline assembly. liburing.h reaches this header,
// whose only use of it is a faster byte swap; without it <linux/swab.h> has the same in C.
#define _ASM_X86_SWAB_H
#include <liburing.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/mman.h>

#define ENTRIES 4096u
#define BUFFERS 2048u  // a power of two
#define BUFFER_BYTES 16384u
#define BATCH 512u

// `user_data` is the kind above bit 32 and the connection below it. src/ring.blood has the same list.
enum { IGNORE, ACCEPT, RECV, SEND, REST };

struct ring {
    struct io_uring io;
    struct io_uring_buf_ring *free_list;
    uint8_t *data;
};

static uint64_t tag(uint64_t kind, uint32_t id) { return kind << 32 | id; }

static struct io_uring_sqe *next_sqe(struct ring *r) {
    struct io_uring_sqe *sqe;
    while (!(sqe = io_uring_get_sqe(&r->io))) io_uring_submit(&r->io);
    return sqe;
}

// 0 where the kernel is older than 6.1 or does not let this process use io_uring.
uint64_t akhal_ring_new(void) {
    struct ring *r = calloc(1, sizeof *r);
    if (!r) return 0;
    struct io_uring_params p = {
        .flags = IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN | IORING_SETUP_SUBMIT_ALL | IORING_SETUP_CQSIZE,
        .cq_entries = ENTRIES * 4,
    };
    if (io_uring_queue_init_params(ENTRIES, &r->io, &p) < 0) { free(r); return 0; }
    io_uring_register_ring_fd(&r->io);
    int err;
    r->data = mmap(NULL, (size_t)BUFFERS * BUFFER_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    r->free_list = r->data == MAP_FAILED ? NULL : io_uring_setup_buf_ring(&r->io, BUFFERS, 0, 0, &err);
    if (!r->free_list) {
        if (r->data != MAP_FAILED) munmap(r->data, (size_t)BUFFERS * BUFFER_BYTES);
        io_uring_queue_exit(&r->io);
        free(r);
        return 0;
    }
    for (unsigned i = 0; i < BUFFERS; i++)
        io_uring_buf_ring_add(r->free_list, r->data + (size_t)i * BUFFER_BYTES, BUFFER_BYTES, (unsigned short)i,
                              io_uring_buf_ring_mask(BUFFERS), (int)i);
    io_uring_buf_ring_advance(r->free_list, BUFFERS);
    return (uintptr_t)r;
}

// io_uring fails a request on a non-blocking descriptor where epoll needs it to.
void akhal_set_nonblocking(int32_t fd, bool on) {
    int f = fcntl(fd, F_GETFL);
    fcntl(fd, F_SETFL, on ? f | O_NONBLOCK : f & ~O_NONBLOCK);
}

void akhal_ring_accept(uint64_t ring, int32_t listener, uint32_t id) {
    struct io_uring_sqe *sqe = next_sqe((struct ring *)(uintptr_t)ring);
    io_uring_prep_multishot_accept(sqe, listener, NULL, NULL, SOCK_CLOEXEC);
    io_uring_sqe_set_data64(sqe, tag(ACCEPT, id));
}

void akhal_ring_recv(uint64_t ring, int32_t fd, uint32_t id) {
    struct io_uring_sqe *sqe = next_sqe((struct ring *)(uintptr_t)ring);
    io_uring_prep_recv_multishot(sqe, fd, NULL, 0, 0);
    sqe->flags |= IOSQE_BUFFER_SELECT;
    sqe->buf_group = 0;
    io_uring_sqe_set_data64(sqe, tag(RECV, id));
}

// Reports, as a REST event, each time the epoll instance `ep` has connections ready, for as long as
// the event carries IORING_CQE_F_MORE.
void akhal_ring_watch(uint64_t ring, int32_t ep) {
    struct io_uring_sqe *sqe = next_sqe((struct ring *)(uintptr_t)ring);
    io_uring_prep_poll_multishot(sqe, ep, POLLIN);
    io_uring_sqe_set_data64(sqe, tag(REST, 0));
}

// `buf` must stay where it is until the SEND event for `id`.
void akhal_ring_send(uint64_t ring, int32_t fd, uint32_t id, const uint8_t *buf, size_t len) {
    struct io_uring_sqe *sqe = next_sqe((struct ring *)(uintptr_t)ring);
    io_uring_prep_send(sqe, fd, buf, len > INT32_MAX ? INT32_MAX : len, MSG_NOSIGNAL);
    io_uring_sqe_set_data64(sqe, tag(SEND, id));
}

static void cancel(struct ring *r, uint64_t what) {
    struct io_uring_sqe *sqe = next_sqe(r);
    io_uring_prep_cancel64(sqe, what, 0);
    io_uring_sqe_set_data64(sqe, tag(IGNORE, 0));
}

void akhal_ring_cancel_recv(uint64_t ring, uint32_t id) { cancel((struct ring *)(uintptr_t)ring, tag(RECV, id)); }

// Ends what is still running on `fd`; each of those requests has its last event later.
void akhal_ring_close(uint64_t ring, int32_t fd, uint32_t id, bool receiving, bool sending) {
    struct ring *r = (struct ring *)(uintptr_t)ring;
    if (receiving) cancel(r, tag(RECV, id));
    if (sending) cancel(r, tag(SEND, id));
    struct io_uring_sqe *sqe = next_sqe(r);
    io_uring_prep_close(sqe, fd);
    io_uring_sqe_set_data64(sqe, tag(IGNORE, 0));
}

// Submits everything and waits for events. Each takes two words of `out`: `user_data`, then the
// flags above the result. Returns the number of events, or -1 when the ring is broken.
int32_t akhal_ring_wait(uint64_t ring, uint64_t *out, size_t cap, int64_t timeout_us) {
    struct ring *r = (struct ring *)(uintptr_t)ring;
    struct __kernel_timespec ts = {.tv_sec = timeout_us / 1000000, .tv_nsec = timeout_us % 1000000 * 1000};
    struct io_uring_cqe *cqes[BATCH];
    int e = io_uring_submit_and_wait_timeout(&r->io, cqes, 1, &ts, NULL);
    if (e < 0 && e != -ETIME && e != -EINTR && e != -EAGAIN && e != -EBUSY) return -1;
    unsigned max = cap / 2 < BATCH ? (unsigned)(cap / 2) : BATCH;
    unsigned n = io_uring_peek_batch_cqe(&r->io, cqes, max);
    for (unsigned i = 0; i < n; i++) {
        out[2 * i] = cqes[i]->user_data;
        out[2 * i + 1] = (uint64_t)cqes[i]->flags << 32 | (uint32_t)cqes[i]->res;
    }
    io_uring_cq_advance(&r->io, n);
    return (int32_t)n;
}

// What buffer `id` received, until it is given back.
const uint8_t *akhal_ring_bytes(uint64_t ring, uint32_t id) {
    return ((struct ring *)(uintptr_t)ring)->data + (size_t)(id % BUFFERS) * BUFFER_BYTES;
}

// Copies what buffer `id` received to `out` and gives the buffer back to the kernel.
void akhal_ring_take(uint64_t ring, uint32_t id, uint8_t *out, size_t len) {
    struct ring *r = (struct ring *)(uintptr_t)ring;
    uint8_t *from = r->data + (size_t)(id % BUFFERS) * BUFFER_BYTES;
    if (len) memcpy(out, from, len < BUFFER_BYTES ? len : BUFFER_BYTES);
    io_uring_buf_ring_add(r->free_list, from, BUFFER_BYTES, (unsigned short)(id % BUFFERS), io_uring_buf_ring_mask(BUFFERS), 0);
    io_uring_buf_ring_advance(r->free_list, 1);
}

// Has `ep` report `fd` once, as `token`, when it next has input or its peer hangs up: added the first
// time, rearmed after.
int32_t akhal_epoll_rest(int32_t ep, int32_t fd, uint32_t token, bool again) {
    struct epoll_event ev = {.events = EPOLLIN | EPOLLRDHUP | EPOLLONESHOT, .data.u32 = token};
    return epoll_ctl(ep, again ? EPOLL_CTL_MOD : EPOLL_CTL_ADD, fd, &ev);
}
