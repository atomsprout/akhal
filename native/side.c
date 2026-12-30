// What a worker waits for beside its clients: requests it makes to other servers, name lookups,
// and tasks handed to the helper processes. All of it sits on one epoll set, whose descriptor the
// worker's own loop watches; nothing here blocks.
//
// A `call` is one question and its answer. A `link` is the socket it travels on, kept for the next
// call to the same place when the other side allows it.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/epoll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "h3.h"

#define AGAIN (-1)
#define DEAD (-2)
#define HEAD_MAX 65536u
#define ADDRS 8
#define IDLE_MAX 64       // links kept open and unused
#define IDLE_SECONDS 15
#define NAMES 64          // names remembered
#define NAME_SECONDS 30
#define LOOKUPS_MAX 32    // lookups at once

enum { LOOKING, DIALING, SHAKING, SENDING, READING };
enum { TO_THE_END = -1, CHUNKED = -2 };

struct addrs { int n; socklen_t len[ADDRS]; struct sockaddr_storage at[ADDRS]; };

struct link {
    int fd;
    SSL *ssl;
    bool tls, used;
    char host[256], port[6];
    time_t idle_since;
    struct call *call;
    struct link *next;
};

struct call {
    uint64_t user;
    int state;
    bool task, no_body, tls, keep, done;
    char host[256], port[6];
    struct addrs to;
    int at;
    struct link *link;
    struct lookup *lookup;
    uint8_t *req;
    size_t req_len, sent;
    uint8_t *in;
    size_t len, cap, max;
    size_t head_from, head_end;   // the status line and the fields in `in`
    size_t scan;                  // chunked: read up to here
    size_t body_len;              // decoded, from `head_end` on
    int64_t need;                 // the length, or how it is told
    int64_t chunk;                // chunked: bytes left of this one, -1 between two
    int status;
    const char *error;
    struct call *next;
};

struct lookup { struct call *call; char host[256], port[6]; struct addrs got; };
struct name { char host[256], port[6]; time_t until; struct addrs got; };

static bool running;  // in `akhal_side_run`, which looks at what is finished before it returns
static int ep = -1, bell[2] = {-1, -1}, lookups;
static struct link *idle;
static int idle_count;
static struct call *finished;
static struct name names[NAMES];
static SSL_CTX *client;
static struct sockaddr_un helpers;
static socklen_t helpers_len;
static int helpers_fd = -1;

static const struct akhal_h3 *h3;
static bool h3_on;  // this worker has a socket for it

static time_t seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC_COARSE, &t);
    return t.tv_sec;
}

void akhal_random(uint8_t *out, size_t len) {
    for (size_t at = 0; at < len;) {
        ssize_t n = getrandom(out + at, len - at, 0);
        if (n > 0) at += (size_t)n;
        else if (errno != EINTR) abort();  // no key may be made of nothing
    }
}

// One per worker, made after the fork. -1 when the process is out of descriptors.
int32_t akhal_side_new(void) {
    idle = NULL;
    idle_count = 0;
    finished = NULL;
    lookups = 0;
    ep = epoll_create1(EPOLL_CLOEXEC);
    if (ep < 0 || pipe2(bell, O_CLOEXEC | O_NONBLOCK) != 0) return -1;
    struct epoll_event ev = {.events = EPOLLIN, .data.ptr = NULL};
    if (epoll_ctl(ep, EPOLL_CTL_ADD, bell[0], &ev) != 0) return -1;
    return ep;
}

int32_t akhal_side_fd(void) { return ep; }

static void watch(struct link *l, uint32_t events) {
    struct epoll_event ev = {.events = events, .data.ptr = l};
    epoll_ctl(ep, EPOLL_CTL_MOD, l->fd, &ev);
}

static void hang_up(struct link *l) {
    if (l->ssl) SSL_free(l->ssl);
    ERR_clear_error();
    close(l->fd);  // leaves the epoll set by itself
    free(l);
}

// The answer is in, or never will be. `error` is NULL when it is in.
static void finish(struct call *c, const char *error) {
    if (c->done) return;
    c->done = true;
    c->error = error;
    struct link *l = c->link;
    c->link = NULL;
    if (l) {
        l->call = NULL;
        if (!error && c->keep && !c->task && idle_count < IDLE_MAX) {
            l->idle_since = seconds();
            l->next = idle;
            idle = l;
            idle_count++;
            watch(l, EPOLLIN | EPOLLRDHUP);
        } else hang_up(l);
    }
    c->next = finished;
    finished = c;
    struct lookup *none = NULL;
    if (!running && write(bell[1], &none, sizeof none) < 0) {}  // full, so it is ringing already
}

static struct link *open_link(struct call *c, int family) {
    int fd = socket(family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return NULL;
    struct link *l = calloc(1, sizeof *l);
    struct epoll_event ev = {.events = EPOLLOUT, .data.ptr = l};
    if (!l || epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) != 0) { close(fd); free(l); return NULL; }
    l->fd = fd;
    l->tls = c->tls;
    memcpy(l->host, c->host, sizeof l->host);
    memcpy(l->port, c->port, sizeof l->port);
    l->call = c;
    c->link = l;
    return l;
}

// Tries the addresses from `c->at` on.
static void dial(struct call *c) {
    while (c->at < c->to.n) {
        int i = c->at++;
        struct link *l = open_link(c, c->to.at[i].ss_family);
        if (!l) break;
        int one = 1;
        setsockopt(l->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        c->state = DIALING;
        if (connect(l->fd, (struct sockaddr *)&c->to.at[i], c->to.len[i]) == 0 || errno == EINPROGRESS) return;
        c->link = NULL;
        hang_up(l);
    }
    finish(c, "cannot connect");
}

static void copy_addrs(struct addrs *to, struct addrinfo *list) {
    for (struct addrinfo *a = list; a && to->n < ADDRS; a = a->ai_next) {
        if (a->ai_addrlen > sizeof to->at[0]) continue;
        memcpy(&to->at[to->n], a->ai_addr, a->ai_addrlen);
        to->len[to->n++] = a->ai_addrlen;
    }
}

static void *look_up(void *arg) {
    struct lookup *k = arg;
    struct addrinfo hint = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM, .ai_flags = AI_ADDRCONFIG}, *list = NULL;
    if (getaddrinfo(k->host, k->port, &hint, &list) == 0) { copy_addrs(&k->got, list); freeaddrinfo(list); }
    while (write(bell[1], &k, sizeof k) < 0 && errno == EINTR) {}
    return NULL;
}

static void resolve(struct call *c) {
    struct addrinfo hint = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM, .ai_flags = AI_NUMERICHOST | AI_NUMERICSERV}, *list = NULL;
    if (getaddrinfo(c->host, c->port, &hint, &list) == 0) {
        copy_addrs(&c->to, list);
        freeaddrinfo(list);
        dial(c);
        return;
    }
    time_t now = seconds();
    for (int i = 0; i < NAMES; i++)
        if (names[i].until > now && !strcmp(names[i].host, c->host) && !strcmp(names[i].port, c->port)) {
            c->to = names[i].got;
            dial(c);
            return;
        }
    struct lookup *k = lookups < LOOKUPS_MAX ? calloc(1, sizeof *k) : NULL;
    if (!k) { finish(c, "too many name lookups"); return; }
    k->call = c;
    memcpy(k->host, c->host, sizeof k->host);
    memcpy(k->port, c->port, sizeof k->port);
    // Signals are the worker's; its loop has to see them.
    sigset_t all, before;
    pthread_t thread;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &before);
    int e = pthread_create(&thread, NULL, look_up, k);
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    if (e) { free(k); finish(c, "too many name lookups"); return; }
    pthread_detach(thread);
    lookups++;
    c->lookup = k;
    c->state = LOOKING;
}

static void looked_up(struct lookup *k) {
    lookups--;
    if (k->got.n) {
        int slot = 0;
        for (int i = 0; i < NAMES; i++) {
            if (!strcmp(names[i].host, k->host) && !strcmp(names[i].port, k->port)) { slot = i; break; }
            if (names[i].until < names[slot].until) slot = i;
        }
        memcpy(names[slot].host, k->host, sizeof k->host);
        memcpy(names[slot].port, k->port, sizeof k->port);
        names[slot].got = k->got;
        names[slot].until = seconds() + NAME_SECONDS;
    }
    struct call *c = k->call;
    if (c) {
        c->lookup = NULL;
        if (k->got.n) { c->to = k->got; dial(c); } else finish(c, "unknown host");
    }
    free(k);
}

static bool start_tls(struct link *l) {
    if (!client) {
        client = SSL_CTX_new(TLS_client_method());
        if (!client) return false;
        SSL_CTX_set_min_proto_version(client, TLS1_2_VERSION);
        SSL_CTX_set_default_verify_paths(client);
        SSL_CTX_set_verify(client, SSL_VERIFY_PEER, NULL);
        SSL_CTX_set_mode(client, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER | SSL_MODE_RELEASE_BUFFERS);
#ifdef SSL_OP_IGNORE_UNEXPECTED_EOF
        SSL_CTX_set_options(client, SSL_OP_NO_RENEGOTIATION);
#endif
    }
    l->ssl = SSL_new(client);
    if (!l->ssl || SSL_set_fd(l->ssl, l->fd) != 1) return false;
    // The certificate has to be for the name, or the address, that was asked for.
    X509_VERIFY_PARAM *want = SSL_get0_param(l->ssl);
    if (X509_VERIFY_PARAM_set1_ip_asc(want, l->host) != 1) {
        ERR_clear_error();
        if (SSL_set_tlsext_host_name(l->ssl, l->host) != 1 || SSL_set1_host(l->ssl, l->host) != 1) return false;
    }
    SSL_set_connect_state(l->ssl);
    return true;
}

static int64_t tls_result(struct link *l, int r) {
    int e = SSL_get_error(l->ssl, r);
    ERR_clear_error();
    if (e == SSL_ERROR_WANT_READ) { watch(l, EPOLLIN); return AGAIN; }
    if (e == SSL_ERROR_WANT_WRITE) { watch(l, EPOLLOUT); return AGAIN; }
    return e == SSL_ERROR_ZERO_RETURN ? 0 : DEAD;
}

static int64_t put(struct link *l, const uint8_t *b, size_t n) {
    if (l->ssl) {
        int r = SSL_write(l->ssl, b, n > INT32_MAX ? INT32_MAX : (int)n);
        return r > 0 ? r : tls_result(l, r);
    }
    ssize_t r = send(l->fd, b, n, MSG_NOSIGNAL);
    if (r >= 0) return r;
    if (errno != EAGAIN && errno != EINTR) return DEAD;
    watch(l, EPOLLOUT);
    return AGAIN;
}

static int64_t take(struct link *l, uint8_t *b, size_t n) {
    if (l->ssl) {
        int r = SSL_read(l->ssl, b, n > INT32_MAX ? INT32_MAX : (int)n);
        return r > 0 ? r : tls_result(l, r);
    }
    ssize_t r = recv(l->fd, b, n, 0);
    if (r >= 0) return r;
    return errno == EAGAIN || errno == EINTR ? AGAIN : DEAD;
}

static bool field_is(const uint8_t *line, size_t n, const char *name, const uint8_t **value, size_t *len) {
    size_t k = strlen(name);
    if (n <= k || line[k] != ':' || strncasecmp((const char *)line, name, k)) return false;
    const uint8_t *v = line + k + 1;
    n -= k + 1;
    while (n && (*v == ' ' || *v == '\t')) { v++; n--; }
    while (n && (v[n - 1] == ' ' || v[n - 1] == '\t')) n--;
    *value = v;
    *len = n;
    return true;
}

static bool ends_with(const uint8_t *v, size_t n, const char *word) {
    size_t k = strlen(word);
    return n >= k && !strncasecmp((const char *)v + n - k, word, k);
}

// Reads the head that ends at `end`. False when it is not one.
static bool read_head(struct call *c, size_t end) {
    const uint8_t *b = c->in + c->head_from;
    size_t n = end - c->head_from;
    if (n < 14 || memcmp(b, "HTTP/1.", 7) || b[8] != ' ') return false;
    for (int i = 9; i < 12; i++) if (b[i] < '0' || b[i] > '9') return false;
    c->status = (b[9] - '0') * 100 + (b[10] - '0') * 10 + (b[11] - '0');
    c->keep = b[7] == '1';
    c->need = TO_THE_END;
    bool chunked = false, sized = false;
    for (size_t at = 0; at + 2 < n;) {
        const uint8_t *stop = memmem(b + at, n - at, "\r\n", 2);
        size_t len = stop ? (size_t)(stop - b) - at : n - at;
        const uint8_t *v;
        size_t m;
        if (field_is(b + at, len, "content-length", &v, &m)) {
            int64_t size = 0;
            if (!m || m > 18) return false;
            for (size_t i = 0; i < m; i++) { if (v[i] < '0' || v[i] > '9') return false; size = size * 10 + (v[i] - '0'); }
            if (sized && size != c->need) return false;
            sized = true;
            c->need = size;
        } else if (field_is(b + at, len, "transfer-encoding", &v, &m)) {
            if (!ends_with(v, m, "chunked")) return false;
            chunked = true;
        } else if (field_is(b + at, len, "connection", &v, &m)) {
            if (ends_with(v, m, "close")) c->keep = false;
        }
        at += len + 2;
    }
    if (chunked) { c->need = CHUNKED; c->chunk = -1; }
    if (c->no_body || c->status == 204 || c->status == 304) c->need = 0;
    if (c->need == TO_THE_END) c->keep = false;
    return true;
}

// Moves what has arrived of a chunked body together. 1 when it is all there, 0 for more, -1 when it
// is not chunked at all.
static int unchunk(struct call *c) {
    for (;;) {
        size_t left = c->len - c->scan;
        if (c->chunk > 0) {
            size_t n = left < (size_t)c->chunk ? left : (size_t)c->chunk;
            memmove(c->in + c->head_end + c->body_len, c->in + c->scan, n);
            c->body_len += n;
            c->scan += n;
            c->chunk -= (int64_t)n;
            if (c->chunk) return 0;
            c->chunk = -2;  // the line's end that follows the bytes
            continue;
        }
        if (c->chunk == -2) {
            if (left < 2) return 0;
            if (memcmp(c->in + c->scan, "\r\n", 2)) return -1;
            c->scan += 2;
            c->chunk = -1;
            continue;
        }
        const uint8_t *line = c->in + c->scan, *stop = memmem(line, left, "\r\n", 2);
        if (!stop) return left > 1024 ? -1 : 0;
        if (c->chunk == -3) {  // trailers, up to an empty line
            c->scan += (size_t)(stop - line) + 2;
            if (stop == line) return 1;
            continue;
        }
        int64_t size = 0;
        const uint8_t *p = line;
        for (; p < stop; p++) {
            int d = *p >= '0' && *p <= '9' ? *p - '0' : (*p | 32) >= 'a' && (*p | 32) <= 'f' ? (*p | 32) - 'a' + 10 : -1;
            if (d < 0) break;
            size = size * 16 + d;
            if (size > (int64_t)1 << 40) return -1;
        }
        if (p == line || (p < stop && *p != ';' && *p != ' ')) return -1;
        c->scan += (size_t)(stop - line) + 2;
        c->chunk = size ? size : -3;
    }
}

// Reads what has arrived. True once the call is over.
static bool digest(struct call *c, bool ended) {
    if (c->task) {
        // A byte that says whether the task did its work, its answer's length, and the answer.
        if (c->len >= 5) {
            size_t n = (size_t)c->in[1] << 24 | (size_t)c->in[2] << 16 | (size_t)c->in[3] << 8 | c->in[4];
            if (c->len >= n + 5) {
                c->status = c->in[0] ? 200 : 500;
                c->head_end = 5;
                c->body_len = n;
                finish(c, NULL);
                return true;
            }
        }
        if (ended) finish(c, "the helper stopped before it answered");
        return ended;
    }
    while (!c->head_end) {
        const uint8_t *b = c->in + c->head_from;
        const uint8_t *stop = c->len > c->head_from ? memmem(b, c->len - c->head_from, "\r\n\r\n", 4) : NULL;
        if (!stop) {
            if (c->len - c->head_from > HEAD_MAX) { finish(c, "the answer is not HTTP"); return true; }
            if (ended) finish(c, "closed before it answered");
            return ended;
        }
        size_t end = (size_t)(stop - c->in) + 4;
        if (!read_head(c, end)) { finish(c, "the answer is not HTTP"); return true; }
        if (c->status < 200) { c->head_from = end; continue; }  // 100 and 103 come before the answer
        c->head_end = c->scan = end;
        if (c->need > (int64_t)c->max) { finish(c, "the answer is too large"); return true; }
    }
    if (c->need == CHUNKED) {
        int r = unchunk(c);
        if (r < 0) { finish(c, "the answer is not HTTP"); return true; }
        if (c->body_len > c->max) { finish(c, "the answer is too large"); return true; }
        if (r > 0) { if (c->scan != c->len) c->keep = false; finish(c, NULL); return true; }
    } else if (c->need == TO_THE_END) {
        c->body_len = c->len - c->head_end;
        if (c->body_len > c->max) { finish(c, "the answer is too large"); return true; }
        if (ended) { finish(c, NULL); return true; }
    } else if (c->len - c->head_end >= (size_t)c->need) {
        if (c->len - c->head_end > (size_t)c->need) c->keep = false;
        c->body_len = (size_t)c->need;
        finish(c, NULL);
        return true;
    }
    if (ended) { finish(c, "closed before the whole answer"); return true; }
    return false;
}

// A kept link may close just as it is used again. Nothing was answered, so the call takes another,
// unless it may have been acted on and is not safe to repeat.
static bool again(struct call *c) {
    struct link *l = c->link;
    if (!l || !l->used || c->len || c->task) return false;
    if (c->sent && c->req[0] == 'P' && c->req[1] != 'U') return false;  // POST, PATCH
    c->link = NULL;
    hang_up(l);
    c->sent = 0;
    c->at = 0;
    if (c->to.n) dial(c); else resolve(c);
    return true;
}

static void drive(struct link *l) {
    struct call *c = l->call;
    if (c->state == DIALING) {
        int e = 0;
        socklen_t n = sizeof e;
        getsockopt(l->fd, SOL_SOCKET, SO_ERROR, &e, &n);
        if (e) { c->link = NULL; hang_up(l); dial(c); return; }
        if (c->tls && !start_tls(l)) { finish(c, "cannot start TLS"); return; }
        c->state = c->tls ? SHAKING : SENDING;
    }
    if (c->state == SHAKING) {
        int r = SSL_do_handshake(l->ssl);
        if (r != 1) {
            bool bad = SSL_get_verify_result(l->ssl) != X509_V_OK;
            if (tls_result(l, r) != AGAIN) finish(c, bad ? "the certificate is not valid for the host" : "the TLS handshake failed");
            return;
        }
        c->state = SENDING;
    }
    if (c->state == SENDING) {
        while (c->sent < c->req_len) {
            int64_t n = put(l, c->req + c->sent, c->req_len - c->sent);
            if (n == AGAIN) return;
            if (n <= 0) { if (!again(c)) finish(c, "closed while it was asked"); return; }
            c->sent += (size_t)n;
        }
        c->state = READING;
        watch(l, EPOLLIN);
    }
    for (;;) {
        if (c->cap - c->len < 16384) {
            size_t cap = c->cap ? c->cap * 2 : 32768;
            uint8_t *p = realloc(c->in, cap);
            if (!p) { finish(c, "out of memory"); return; }
            c->in = p;
            c->cap = cap;
        }
        int64_t n = take(l, c->in + c->len, c->cap - c->len);
        if (n == AGAIN) return;
        if (n < 0 && !c->len && again(c)) return;
        if (n == 0 && !c->len && again(c)) return;
        if (n < 0) { finish(c, "closed before the whole answer"); return; }
        c->len += (size_t)n;
        if (digest(c, n == 0)) return;
    }
}

static void forget_idle(struct link *l) {
    for (struct link **p = &idle; *p; p = &(*p)->next)
        if (*p == l) { *p = l->next; idle_count--; hang_up(l); return; }
}

// Goes on with everything that can go on. Writes the `user` of the calls that are over to `out`
// and returns how many; call it again while it fills `out`.
int32_t akhal_side_run(uint64_t *out, size_t cap) {
    struct epoll_event ev;
    running = true;
    // One event at a time, because handling one may close what the next was about. Bounded, so that
    // the clients have their turn.
    for (int i = 0; i < 256 && epoll_wait(ep, &ev, 1, 0) == 1; i++) {
        struct link *l = ev.data.ptr;
        if (ev.data.ptr == &h3) {
            // The application answers before more is read, so that what is asked at once is sent at once.
            h3->ready();
            break;
        }
        if (!l) {
            struct lookup *k;
            while (read(bell[0], &k, sizeof k) == (ssize_t)sizeof k) if (k) looked_up(k);
        } else if (!l->call) forget_idle(l);  // the other side closed it, or says what nobody asked
        else drive(l);
    }
    running = false;
    int32_t n = 0;
    while (finished && (size_t)n < cap) {
        struct call *c = finished;
        finished = c->next;
        c->next = NULL;
        out[n++] = c->user;
    }
    return n;
}

// Once a second: closes links nobody has used for a while.
void akhal_side_tick(void) {
    if (h3 && h3_on) h3->tick();
    time_t now = seconds();
    for (struct link **p = &idle; *p;) {
        struct link *l = *p;
        if (now - l->idle_since < IDLE_SECONDS) { p = &l->next; continue; }
        *p = l->next;
        idle_count--;
        hang_up(l);
    }
}

static struct call *new_call(uint64_t user, size_t req_len) {
    struct call *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->user = user;
    c->req = malloc(req_len ? req_len : 1);
    c->req_len = req_len;
    if (!c->req) { free(c); return NULL; }
    return c;
}

// Asks `host` the request in `req`, whole and ready to send. What came of it is told by
// `akhal_side_run`, even when it fails here. 0 when there is no memory for it.
uint64_t akhal_call_http(uint64_t user, const uint8_t *host, size_t host_len, uint32_t port, bool tls, bool no_body,
                         const uint8_t *req, size_t req_len, uint64_t max) {
    struct call *c = new_call(user, req_len);
    if (!c) return 0;
    memcpy(c->req, req, req_len);
    c->tls = tls;
    c->no_body = no_body;
    c->max = max;
    snprintf(c->port, sizeof c->port, "%u", port & 0xffff);
    if (!host_len || host_len >= sizeof c->host) { finish(c, "unknown host"); return (uintptr_t)c; }
    memcpy(c->host, host, host_len);
    for (struct link **p = &idle; *p; p = &(*p)->next) {
        struct link *l = *p;
        if (l->tls != tls || strcmp(l->host, c->host) || strcmp(l->port, c->port)) continue;
        *p = l->next;
        idle_count--;
        l->next = NULL;
        l->used = true;
        l->call = c;
        c->link = l;
        c->state = SENDING;
        watch(l, EPOLLOUT);
        return (uintptr_t)c;
    }
    resolve(c);
    return (uintptr_t)c;
}

int64_t akhal_call_status(uint64_t call) {
    struct call *c = (struct call *)(uintptr_t)call;
    return c->error ? 0 : c->status;
}

static size_t copy_out(const void *from, size_t n, uint8_t *out, size_t cap) {
    if (n > cap) n = cap;
    if (n) memcpy(out, from, n);
    return n;
}

// The parts of a finished call: 0 the error, 1 the fields of the head, 2 the body.
static const void *part(struct call *c, int32_t which, size_t *n) {
    if (which == 0) { *n = c->error ? strlen(c->error) : 0; return c->error; }
    if (c->error || (which == 1 && c->task)) { *n = 0; return NULL; }
    if (which == 2) { *n = c->body_len; return c->in + c->head_end; }
    const uint8_t *b = c->in + c->head_from, *line = memmem(b, c->head_end - c->head_from, "\r\n", 2);
    *n = (size_t)(c->in + c->head_end - 2 - (line + 2));
    return line + 2;
}

// Whether it is a task whose helper said that it failed.
bool akhal_call_failed(uint64_t call) {
    const struct call *c = (const struct call *)(uintptr_t)call;
    return c->task && c->status == 500;
}

uint64_t akhal_call_size(uint64_t call, int32_t which) {
    size_t n;
    part((struct call *)(uintptr_t)call, which, &n);
    return n;
}

void akhal_call_copy(uint64_t call, int32_t which, uint8_t *out, size_t cap) {
    size_t n;
    const void *p = part((struct call *)(uintptr_t)call, which, &n);
    copy_out(p, n, out, cap);
}

// Frees a call, over or not.
void akhal_call_free(uint64_t call) {
    struct call *c = (struct call *)(uintptr_t)call;
    if (c->lookup) c->lookup->call = NULL;
    if (c->link) hang_up(c->link);
    for (struct call **p = &finished; *p; p = &(*p)->next) if (*p == c) { *p = c->next; break; }
    free(c->req);
    free(c->in);
    free(c);
}

// ---- tasks: a call over a socket of the kernel's own to whichever helper process is free

// Made by the supervisor before the first fork, so that workers and helpers share it.
bool akhal_helpers_listen(void) {
    helpers_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (helpers_fd < 0) return false;
    struct sockaddr_un any = {.sun_family = AF_UNIX};
    helpers_len = sizeof helpers;
    // With no name given the kernel picks one that is not on the file system.
    return bind(helpers_fd, (struct sockaddr *)&any, sizeof(sa_family_t)) == 0 && listen(helpers_fd, 4096) == 0 &&
           getsockname(helpers_fd, (struct sockaddr *)&helpers, &helpers_len) == 0;
}

static void put_u32(uint8_t *b, size_t n) {
    b[0] = (uint8_t)(n >> 24); b[1] = (uint8_t)(n >> 16); b[2] = (uint8_t)(n >> 8); b[3] = (uint8_t)n;
}

static size_t get_u32(const uint8_t *b) { return (size_t)b[0] << 24 | (size_t)b[1] << 16 | (size_t)b[2] << 8 | b[3]; }

uint64_t akhal_call_task(uint64_t user, const uint8_t *name, size_t name_len, const uint8_t *input, size_t input_len) {
    struct call *c = new_call(user, 8 + name_len + input_len);
    if (!c) return 0;
    c->task = true;
    c->max = SIZE_MAX;
    put_u32(c->req, name_len);
    put_u32(c->req + 4, input_len);
    if (name_len) memcpy(c->req + 8, name, name_len);
    if (input_len) memcpy(c->req + 8 + name_len, input, input_len);
    if (helpers_fd < 0) { finish(c, "no helpers: set Options.helpers"); return (uintptr_t)c; }
    struct link *l = open_link(c, AF_UNIX);
    if (!l) { finish(c, "out of descriptors"); return (uintptr_t)c; }
    c->state = SENDING;
    if (connect(l->fd, (struct sockaddr *)&helpers, helpers_len) != 0) finish(c, "the helpers are too busy");
    return (uintptr_t)c;
}

static int job = -1;
static uint8_t *job_bytes;
static size_t job_name, job_input;

static bool read_all(int fd, uint8_t *b, size_t n) {
    while (n) {
        ssize_t r = recv(fd, b, n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        b += r;
        n -= (size_t)r;
    }
    return true;
}

// In a helper: waits for a task. False when the process is to stop.
bool akhal_job_wait(void) {
    extern bool akhal_stopping(void);
    while (!akhal_stopping()) {
        struct timeval patience = {.tv_sec = 1};
        setsockopt(helpers_fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
        job = accept4(helpers_fd, NULL, NULL, SOCK_CLOEXEC);
        if (job < 0) continue;
        struct ucred who;
        socklen_t n = sizeof who;
        uint8_t head[8];
        // The name is one any program on the machine can find, so only this user's may use it.
        if (getsockopt(job, SOL_SOCKET, SO_PEERCRED, &who, &n) == 0 && who.uid == geteuid() && read_all(job, head, 8)) {
            job_name = get_u32(head);
            job_input = get_u32(head + 4);
            job_bytes = malloc(job_name + job_input + 1);
            if (job_bytes && read_all(job, job_bytes, job_name + job_input)) return true;
            free(job_bytes);
            job_bytes = NULL;
        }
        close(job);
        job = -1;
    }
    return false;
}

uint64_t akhal_job_size(bool input) { return input ? job_input : job_name; }
void akhal_job_copy(bool input, uint8_t *out, size_t cap) {
    copy_out(input ? job_bytes + job_name : job_bytes, input ? job_input : job_name, out, cap);
}

void akhal_job_done(bool ok, const uint8_t *answer, size_t len) {
    uint8_t head[5] = {ok};
    put_u32(head + 1, len);
    if (send(job, head, 5, MSG_NOSIGNAL) == 5) {
        while (len) {
            ssize_t n = send(job, answer, len, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            answer += n;
            len -= (size_t)n;
        }
    }
    close(job);
    job = -1;
    free(job_bytes);
    job_bytes = NULL;
}

// ---- HTTP/3, where the application has the package for it. Its socket is in the same epoll set.

void akhal_h3_register(const struct akhal_h3 *with, size_t size) { if (size == sizeof *with) h3 = with; }

// 0, or what is wrong: 1 for no package, 2 for the certificate.
int32_t akhal_h3_load(const char *cert, const char *key) { return !h3 ? 1 : h3->load(cert, key) ? 0 : 2; }
int32_t akhal_h3_bind(const char *host, uint32_t port) { return h3->bind(host, (uint16_t)port); }
bool akhal_h3_start(int32_t fd, uint64_t max_body, uint64_t max_held, int64_t request_ms, int64_t idle_ms) {
    h3_on = h3->start(fd, ep, &h3, max_body, max_held, request_ms, idle_ms);
    return h3_on;
}

static uint64_t h3_number;
// The length of the next request, or 0; `akhal_h3_number` is what to answer it by.
uint64_t akhal_h3_next(void) {
    size_t len = 0;
    h3_number = h3->next(&len);
    return h3_number ? len : 0;
}
uint64_t akhal_h3_number(void) { return h3_number; }
void akhal_h3_take(uint8_t *out, size_t cap) { (void)cap; h3->take(h3_number, out); }
void akhal_h3_answer(uint64_t number, uint32_t code, uint8_t *lines, size_t n, const uint8_t *body, size_t len, bool bodiless, bool more) {
    h3->answer(number, (int)code, lines, n, body, len, bodiless, more);
}
void akhal_h3_write(uint64_t number, const uint8_t *body, size_t len, bool more) { h3->write(number, body, len, more); }
uint64_t akhal_h3_ahead(uint64_t number) { return h3->ahead(number); }
void akhal_h3_flush(void) { h3->flush(); }
