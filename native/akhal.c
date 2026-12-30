// The system calls and the OpenSSL calls Akhal makes, behind flat functions.
// I/O functions return a byte count, 0 for end of stream, -1 for "try again", -2 for a dead peer.
#define _GNU_SOURCE
#include <fcntl.h>
#include <sys/ioctl.h>
#include <linux/sockios.h>
#include <sys/stat.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define AGAIN (-1)
#define DEAD (-2)

static int64_t io_error(void) {
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? AGAIN : DEAD;
}

int64_t akhal_recv(int32_t fd, uint8_t *buf, size_t len) {
    ssize_t n = recv(fd, buf, len, 0);
    return n >= 0 ? n : io_error();
}

int64_t akhal_send(int32_t fd, const uint8_t *buf, size_t len) {
    ssize_t n = send(fd, buf, len, MSG_NOSIGNAL);
    return n >= 0 ? n : io_error();
}

void akhal_close(int32_t fd) { close(fd); }

// A descriptor, -1 when none is waiting, -2 when the process is out of descriptors or memory.
int32_t akhal_accept(int32_t listener) {
    for (;;) {
        int fd = accept4(listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd >= 0) return fd;
        if (errno == EINTR || errno == ECONNABORTED) continue;
        return errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM ? DEAD : AGAIN;
    }
}

// Accepted sockets inherit TCP_NODELAY from their listener.
void akhal_listener_options(int32_t fd) {
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
}

int32_t akhal_epoll_new(void) { return epoll_create1(EPOLL_CLOEXEC); }

int32_t akhal_epoll_add(int32_t ep, int32_t fd, uint32_t token, bool edge) {
    struct epoll_event ev = {0};
    ev.events = edge ? (uint32_t)(EPOLLIN | EPOLLOUT | EPOLLRDHUP) | EPOLLET : (uint32_t)EPOLLIN;
    ev.data.u32 = token;
    return epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
}

void akhal_epoll_del(int32_t ep, int32_t fd) { epoll_ctl(ep, EPOLL_CTL_DEL, fd, NULL); }

// Fills `out` with one word per event: the token, with the top bit set when the peer hung up.
int32_t akhal_epoll_wait(int32_t ep, uint32_t *out, size_t cap, int64_t timeout_us) {
    struct epoll_event ev[512];
    int max = cap < 512 ? (int)cap : 512;
    struct timespec ts = {.tv_sec = timeout_us / 1000000, .tv_nsec = timeout_us % 1000000 * 1000};
    int n = epoll_pwait2(ep, ev, max, &ts, NULL);
    if (n < 0 && (errno == ENOSYS || errno == EPERM)) n = epoll_wait(ep, ev, max, (int)((timeout_us + 999) / 1000));
    if (n < 0) return errno == EINTR ? 0 : -1;
    for (int i = 0; i < n; i++) {
        uint32_t hup = ev[i].events & (EPOLLRDHUP | EPOLLHUP | EPOLLERR) ? 0x80000000u : 0;
        out[i] = ev[i].data.u32 | hup;
    }
    return n;
}

int64_t akhal_now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

int64_t akhal_unix_seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME_COARSE, &t);
    return t.tv_sec;
}

// ---- processes

static volatile sig_atomic_t stopping;
static void on_stop(int sig) { (void)sig; stopping = 1; }

static void stop_signals(int how) {
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigprocmask(how, &set, NULL);
}

void akhal_supervise_begin(void) {
    struct rlimit r;
    if (getrlimit(RLIMIT_NOFILE, &r) == 0) { r.rlim_cur = r.rlim_max; setrlimit(RLIMIT_NOFILE, &r); }
    struct sigaction sa = {0};
    sa.sa_handler = on_stop;  // no SA_RESTART: waitpid and epoll_wait must return
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);  // OpenSSL writes with write(), which raises it when the peer has gone
}

bool akhal_stopping(void) { return stopping != 0; }

// 0 in the child, which dies with its parent and, when `cpu` is not negative, stays on one of the
// CPUs the process may use.
int32_t akhal_fork(int32_t cpu) {
    pid_t parent = getpid();
    stop_signals(SIG_BLOCK);
    pid_t pid = fork();
    stop_signals(SIG_UNBLOCK);
    if (pid != 0) return pid;
    prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (getppid() != parent) _exit(0);
    cpu_set_t all, one;
    if (cpu >= 0 && sched_getaffinity(0, sizeof all, &all) == 0) {
        int nth = cpu;
        for (int c = 0; c < CPU_SETSIZE; c++) {
            if (CPU_ISSET(c, &all) && nth-- == 0) {
                CPU_ZERO(&one);
                CPU_SET(c, &one);
                sched_setaffinity(0, sizeof one, &one);
                break;
            }
        }
    }
    return 0;
}

int32_t akhal_cpus(void) {
    cpu_set_t all;
    return sched_getaffinity(0, sizeof all, &all) == 0 ? CPU_COUNT(&all) : 1;
}

// The process that ended, 0 when a signal interrupted the wait, -1 when there are none.
int32_t akhal_wait_child(void) {
    pid_t pid = waitpid(-1, NULL, 0);
    return pid > 0 ? pid : errno == EINTR ? 0 : -1;
}

void akhal_terminate(int32_t pid) { if (pid > 0) kill(pid, SIGTERM); }
void akhal_sleep_ms(uint32_t ms) { usleep(ms * 1000); }
void akhal_exit(int32_t code) { _exit(code); }

// ---- TLS

// The client's list is "len byte, bytes" over and over. We answer with the first of ours it
// offers, and with nothing at all when it offers none of them.
static int pick_alpn(SSL *ssl, const unsigned char **out, unsigned char *outlen,
                     const unsigned char *in, unsigned int inlen, void *arg) {
    static const char *const with_h2[] = {"h2", "http/1.1", NULL};
    static const char *const h1_only[] = {"http/1.1", NULL};
    const char *const *ours = arg ? with_h2 : h1_only;
    (void)ssl;
    for (size_t k = 0; ours[k]; k++) {
        size_t n = strlen(ours[k]);
        for (unsigned int i = 0; i < inlen; i += 1u + in[i]) {
            if (i + 1u + in[i] > inlen) break;
            if (in[i] == n && memcmp(in + i + 1, ours[k], n) == 0) {
                *out = in + i + 1;
                *outlen = in[i];
                return SSL_TLSEXT_ERR_OK;
            }
        }
    }
    return SSL_TLSEXT_ERR_ALERT_FATAL;
}

// 0 when the certificate or the key cannot be used.
uint64_t akhal_tls_new(const char *cert, const char *key, int32_t with_h2) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return 0;
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_NO_RENEGOTIATION | SSL_OP_NO_COMPRESSION);
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER | SSL_MODE_RELEASE_BUFFERS);
    SSL_CTX_set_read_ahead(ctx, 1);  // one read for a whole record, not one for its header first
    SSL_CTX_set_alpn_select_cb(ctx, pick_alpn, with_h2 ? (void *)ctx : NULL);
    if (SSL_CTX_use_certificate_chain_file(ctx, cert) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, key, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_check_private_key(ctx) != 1) {
        ERR_clear_error();
        SSL_CTX_free(ctx);
        return 0;
    }
    return (uint64_t)(uintptr_t)ctx;
}

// A listener whose certificate may be replaced under it reads the pair again at every handshake,
// so a renewed certificate is served without a restart.
struct akhal_pair { char cert[4096]; char key[4096]; };

static int load_pair(SSL *ssl, void *arg) {
    struct akhal_pair *pair = arg;
    if (SSL_use_certificate_chain_file(ssl, pair->cert) != 1 ||
        SSL_use_PrivateKey_file(ssl, pair->key, SSL_FILETYPE_PEM) != 1) {
        ERR_clear_error();
        return 0;
    }
    return 1;
}

uint64_t akhal_tls_rotating(uint64_t ctx, const char *cert, const char *key) {
    SSL_CTX *c = (SSL_CTX *)(uintptr_t)ctx;
    struct akhal_pair *pair = calloc(1, sizeof *pair);
    if (!pair || strlen(cert) >= sizeof pair->cert || strlen(key) >= sizeof pair->key) {
        free(pair);
        return 0;
    }
    memcpy(pair->cert, cert, strlen(cert));
    memcpy(pair->key, key, strlen(key));
    SSL_CTX_set_cert_cb(c, load_pair, pair);
    return ctx;
}

uint64_t akhal_tls_open(uint64_t ctx, int32_t fd) {
    SSL *ssl = SSL_new((SSL_CTX *)(uintptr_t)ctx);
    if (!ssl) return 0;
    if (SSL_set_fd(ssl, fd) != 1) { SSL_free(ssl); return 0; }
    SSL_set_accept_state(ssl);
    return (uint64_t)(uintptr_t)ssl;
}

// On io_uring OpenSSL does not touch the socket. It reads the bytes of the one buffer offered last
// and writes to `sealed`, which is one per worker: the caller collects it before it turns to
// another connection.
const uint8_t *akhal_ring_bytes(uint64_t ring, uint32_t id);

static struct { const uint8_t *at; size_t len; } offered;
static struct { uint8_t *at; size_t len, cap; } sealed;

static int offered_read(BIO *b, char *out, int len) {
    BIO_clear_retry_flags(b);
    if (len <= 0) return 0;
    if (!offered.len) { BIO_set_retry_read(b); return -1; }
    size_t n = (size_t)len < offered.len ? (size_t)len : offered.len;
    memcpy(out, offered.at, n);
    offered.at += n;
    offered.len -= n;
    return (int)n;
}

static int sealed_write(BIO *b, const char *in, int len) {
    BIO_clear_retry_flags(b);
    if (len <= 0) return 0;
    if (sealed.cap - sealed.len < (size_t)len) {
        size_t cap = (sealed.len + (size_t)len) * 2;
        uint8_t *p = realloc(sealed.at, cap);
        if (!p) return -1;
        sealed.at = p;
        sealed.cap = cap;
    }
    memcpy(sealed.at + sealed.len, in, (size_t)len);
    sealed.len += (size_t)len;
    return len;
}

static long buffer_ctrl(BIO *b, int cmd, long num, void *ptr) {
    (void)b; (void)num; (void)ptr;
    return cmd == BIO_CTRL_FLUSH;
}

uint64_t akhal_tls_join(uint64_t ctx) {
    static BIO_METHOD *how;
    if (!how) {
        how = BIO_meth_new(BIO_get_new_index() | BIO_TYPE_SOURCE_SINK, "akhal");
        if (!how) return 0;
        BIO_meth_set_read(how, offered_read);
        BIO_meth_set_write(how, sealed_write);
        BIO_meth_set_ctrl(how, buffer_ctrl);
    }
    SSL *ssl = SSL_new((SSL_CTX *)(uintptr_t)ctx);
    BIO *b = ssl ? BIO_new(how) : NULL;
    if (!b) { ERR_clear_error(); SSL_free(ssl); return 0; }
    BIO_set_init(b, 1);
    SSL_set_bio(ssl, b, b);
    SSL_set_accept_state(ssl);
    return (uint64_t)(uintptr_t)ssl;
}

// The bytes the next reads of `ssl` decrypt. Reading until AGAIN takes all of them.
void akhal_tls_offer(uint64_t ring, uint32_t slot, uint64_t len) {
    offered.at = akhal_ring_bytes(ring, slot);
    offered.len = len;
}

uint64_t akhal_tls_pending(void) { return sealed.len; }

void akhal_tls_collect(uint8_t *out, size_t len) {
    if (len && len == sealed.len) memcpy(out, sealed.at, len);
    sealed.len = 0;
}

// Adds close_notify to what is to be sent.
void akhal_tls_goodbye(uint64_t s) {
    SSL *ssl = (SSL *)(uintptr_t)s;
    if (SSL_is_init_finished(ssl)) SSL_shutdown(ssl);
    ERR_clear_error();
}

static int64_t tls_result(SSL *ssl, int r) {
    int e = SSL_get_error(ssl, r);
    if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) return AGAIN;
    ERR_clear_error();
    return e == SSL_ERROR_ZERO_RETURN ? 0 : DEAD;
}

int64_t akhal_tls_read(uint64_t s, uint8_t *buf, size_t len) {
    SSL *ssl = (SSL *)(uintptr_t)s;
    int r = SSL_read(ssl, buf, len > INT32_MAX ? INT32_MAX : (int)len);
    return r > 0 ? r : tls_result(ssl, r);
}

int64_t akhal_tls_write(uint64_t s, const uint8_t *buf, size_t len) {
    SSL *ssl = (SSL *)(uintptr_t)s;
    int r = SSL_write(ssl, buf, len > INT32_MAX ? INT32_MAX : (int)len);
    if (r > 0) return r;
    int64_t e = tls_result(ssl, r);
    return e == 0 ? DEAD : e;
}

// `clean` sends close_notify first; it must be false after a fatal error.
void akhal_tls_close(uint64_t s, bool clean) {
    SSL *ssl = (SSL *)(uintptr_t)s;
    if (clean && SSL_is_init_finished(ssl)) SSL_shutdown(ssl);
    ERR_clear_error();
    SSL_free(ssl);
}

// ---- files, for the static file handler

// What tells one state of a file from another. A file that was written a moment ago may be written
// again within the same tick of the clock its times are taken from, so it is given a time that no file
// has, and is read again until it has rested.
static void look_at(const struct stat *info, int64_t *look) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    look[0] = (int64_t)info->st_size;
    look[1] = (int64_t)info->st_ino;
    look[2] = (int64_t)info->st_mtim.tv_sec * 1000000000 + info->st_mtim.tv_nsec;
    look[3] = (int64_t)info->st_ctim.tv_sec * 1000000000 + info->st_ctim.tv_nsec;
    int64_t age = (int64_t)now.tv_sec * 1000000000 + now.tv_nsec - look[3];
    if (age >= 0 && age < 20000000) look[3] = -1;
}

// Opens a regular file to be read. The descriptor, or -1.
int32_t akhal_file_open(const char *path, int64_t *look, size_t count) {
    struct stat info;
    // Not to wait for the other end of a pipe that somebody put there.
    int fd = count < 4 ? -1 : open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -1;
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) { close(fd); return -1; }
    look_at(&info, look);
    return fd;
}

bool akhal_file_look(const char *path, int64_t *look, size_t count) {
    struct stat info;
    if (count < 4 || stat(path, &info) != 0 || !S_ISREG(info.st_mode)) return false;
    look_at(&info, look);
    return true;
}

// Whether the open file is as it was, and still the one its name leads to: a file that is replaced,
// removed or renamed changes its `ctime`.
bool akhal_file_same(int32_t fd, const int64_t *look, size_t count) {
    struct stat info;
    int64_t now[4];
    if (count < 4 || fstat(fd, &info) != 0 || info.st_nlink == 0) return false;
    look_at(&info, now);
    return memcmp(now, look, sizeof now) == 0 && now[3] != -1;
}

// Reads the whole file into `buf`. The bytes read, or -1.
int64_t akhal_file_read(int32_t fd, uint8_t *buf, size_t cap) {
    size_t at = 0;
    while (at < cap) {
        ssize_t n = pread(fd, buf + at, cap - at, (off_t)at);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (n == 0) break;
        at += (size_t)n;
    }
    return (int64_t)at;
}

// This worker's own resident memory, or 0 where it cannot be read. The cgroup's number is not
// asked for: on a shared machine it counts what other programs are using.
int64_t akhal_mem_used(void) {
    char buf[64];
    int fd = open("/proc/self/statm", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = 0;
    char *rest = NULL;
    strtoll(buf, &rest, 10);
    if (!rest) return 0;
    return (int64_t)strtoll(rest, NULL, 10) * (int64_t)sysconf(_SC_PAGESIZE);
}

// Makes `fd` close without waiting: the next close sends a reset, and the kernel lets go of what
// it was holding to send. For a connection being closed to make room, that is the point.
void akhal_abort(int fd) {
    struct linger none = { .l_onoff = 1, .l_linger = 0 };
    setsockopt(fd, SOL_SOCKET, SO_LINGER, &none, sizeof none);
}

// The bytes the kernel still holds to send on `fd`: what a client has been given and has not read.
int64_t akhal_outq(int fd) {
    int n = 0;
    if (ioctl(fd, TIOCOUTQ, &n) != 0) return 0;
    return (int64_t)n;
}
