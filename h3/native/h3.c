// HTTP/3 for Akhal: QUIC by ngtcp2, HTTP/3 and QPACK by nghttp3, TLS 1.3 by OpenSSL 3.5 or newer.
//
// Every worker has a UDP socket of its own on each address (SO_REUSEPORT), and the kernel keeps a
// client's datagrams on the same one. The supervisor opens the sockets, so that a worker that is
// replaced leaves the others' share of the clients as it was. A worker runs this from the epoll set it
// has for its other side business; nothing here blocks and nothing starts a thread.
//
// A request is handed over whole, as the HTTP/1.1 request it stands for, and answered by its number.
// Numbers are not used twice, so an answer to a request the client has taken back goes nowhere.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/udp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/epoll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <nghttp3/nghttp3.h>
#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>
#include <openssl/err.h>
#include <openssl/ssl.h>

#include "h3.h"

#define CID_LEN 18
#define MAX_CONNS 16384           // connections one worker holds
#define EASY_HANDSHAKES 256       // more unfinished ones than this, and a client has to prove its address
#define MAX_HEAD (64 * 1024)      // field bytes of one request
#define STREAMS 128               // requests one connection may have open at a time
#define STREAM_WINDOW (256 * 1024)
#define CONN_WINDOW (1024 * 1024)
#define RECV_COUNT 16
#define RECV_ROUNDS 8
#define DATAGRAM 65536
#define TURNS 8                   // sends of up to 64 KiB one connection gets before the next has its turn
#define NONE ((size_t)-1)

struct chunk { struct chunk *next; size_t len, given; uint8_t data[]; };

struct stream {
    uint32_t serial, next_free;
    struct conn *conn;            // NULL when the slot is free
    struct stream *prev, *next;   // the connection's others
    int64_t id;
    nghttp3_rcbuf *method, *path, *authority;
    uint8_t *fields, *body;
    size_t fields_len, fields_cap, body_len, body_cap;
    int refuse;                   // the status it is refused with, or 0
    bool sized;                   // it gave its length
    bool whole, taken, answered, more;
    int64_t since;                // milliseconds; when the client last did its part
    struct chunk *first, *last;   // the answer's body, up to what the client has confirmed
    size_t waiting;               // bytes of it not handed to nghttp3 yet
};

struct conn {
    ngtcp2_conn *quic;
    nghttp3_conn *http;
    ngtcp2_crypto_ossl_ctx *crypto;
    ngtcp2_crypto_conn_ref ref;
    SSL *ssl;
    struct door *door;
    struct sockaddr_storage local, remote;
    socklen_t local_len, remote_len;
    struct stream *streams;
    struct conn *prev, *next, *next_dirty;
    bool dirty, greeted;
    uint8_t *last_words;          // the packet that closed it, while the client may still not have it
    size_t last_len, asked;
    int64_t since;
    uint64_t expiry;
    size_t heap;
};

struct door { int fd; struct sockaddr_storage at; socklen_t at_len; bool blocked; };
struct cid { struct cid *next; struct conn *conn; uint8_t len; uint8_t data[NGTCP2_MAX_CIDLEN]; };

// Made by the supervisor, and the same in every worker.
static SSL_CTX *tls;
static char *cert_path, *key_path;
static struct timespec cert_time;
static uint8_t secret[32];

// The worker's own.
static struct door doors[4];
static int door_count, ep = -1, clock_fd = -1;
static void *side_tag;
static size_t max_body, max_held, held;
static int64_t request_ms, idle_ms;
static struct cid **cids;
static size_t cid_mask, cid_count;
static uint64_t cid_key[2];
static struct conn *conns, *dirty_first, *dirty_last;
static size_t conn_count, unfinished;
static struct conn **heap;
static size_t heap_len, heap_cap;
static uint64_t armed = UINT64_MAX;
static struct stream **slots;     // each allocated once, so that a pointer to one stays good
static size_t slot_count, slot_cap;
static uint32_t slot_free = UINT32_MAX;
static uint64_t *queue;           // requests ready for the application
static size_t queue_at, queue_len, queue_cap;
static uint8_t *recv_room, *send_room;
// The datagrams the socket did not take, and where they go.
static struct { size_t len, size; struct sockaddr_storage to, from; socklen_t to_len; uint8_t ecn; struct door *door; } stuck;

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
static int64_t now_ms(void) { return (int64_t)(now_ns() / 1000000u); }

static void fill_random(uint8_t *out, size_t n) {
    for (size_t at = 0; at < n;) {
        ssize_t got = getrandom(out + at, n - at, 0);
        if (got > 0) at += (size_t)got;
        else if (errno != EINTR) abort();
    }
}

// ---- requests, by number

static struct stream *stream_of(uint64_t number) {
    size_t slot = (size_t)(number & 0xffffffffu) - 1;
    if (slot >= slot_count) return NULL;
    struct stream *s = slots[slot];
    return s->conn && s->serial == number >> 32 ? s : NULL;
}

static uint64_t number_of(struct stream *s, size_t slot) { return (uint64_t)s->serial << 32 | (slot + 1); }

static struct stream *new_stream(struct conn *c, int64_t id, size_t *slot) {
    struct stream *s;
    if (slot_free != UINT32_MAX) {
        *slot = slot_free;
        s = slots[*slot];
        slot_free = s->next_free;
    } else {
        if (slot_count == slot_cap) {
            size_t cap = slot_cap ? slot_cap * 2 : 256;
            struct stream **more = realloc(slots, cap * sizeof *more);
            if (!more) return NULL;
            slots = more;
            slot_cap = cap;
        }
        s = calloc(1, sizeof *s);
        if (!s) return NULL;
        *slot = slot_count;
        slots[slot_count++] = s;
    }
    uint32_t serial = s->serial + 1;
    memset(s, 0, sizeof *s);
    s->serial = serial ? serial : 1;
    s->next_free = (uint32_t)*slot;  // its own place while it is in use
    s->conn = c;
    s->id = id;
    s->since = now_ms();
    s->next = c->streams;
    if (s->next) s->next->prev = s;
    c->streams = s;
    return s;
}

static void drop_request(struct stream *s) {
    if (s->method) nghttp3_rcbuf_decref(s->method);
    if (s->path) nghttp3_rcbuf_decref(s->path);
    if (s->authority) nghttp3_rcbuf_decref(s->authority);
    s->method = s->path = s->authority = NULL;
    held -= s->fields_cap + s->body_cap;
    free(s->fields);
    free(s->body);
    s->fields = s->body = NULL;
    s->fields_len = s->fields_cap = s->body_len = s->body_cap = 0;
}

static void drop_first(struct stream *s) {
    struct chunk *k = s->first;
    s->first = k->next;
    if (!s->first) s->last = NULL;
    held -= sizeof *k + k->len;
    free(k);
}

static void free_stream(struct stream *s) {
    drop_request(s);
    while (s->first) drop_first(s);
    if (s->prev) s->prev->next = s->next; else s->conn->streams = s->next;
    if (s->next) s->next->prev = s->prev;
    s->conn = NULL;
    uint32_t slot = s->next_free;
    s->next_free = slot_free;
    slot_free = slot;
}

static bool grow(uint8_t **b, size_t *cap, size_t need) {
    if (need <= *cap) return true;
    size_t to = *cap ? *cap * 2 : 256;
    while (to < need) to *= 2;
    if (held + to - *cap > max_held) return false;
    uint8_t *more = realloc(*b, to);
    if (!more) return false;
    held += to - *cap;
    *b = more;
    *cap = to;
    return true;
}

// ---- connections, by the identifiers in their packets

static size_t cid_slot(const uint8_t *data, size_t len) {
    // Clients choose the first identifier, so where one lands must not be theirs to know.
    uint64_t a = 0, b = 0, d = 0;
    memcpy(&a, data, len < 8 ? len : 8);
    if (len > 8) memcpy(&b, data + 8, len - 8 < 8 ? len - 8 : 8);
    if (len > 16) memcpy(&d, data + 16, len - 16);
    __uint128_t m = (__uint128_t)(a ^ cid_key[0]) * (b ^ cid_key[1]);
    uint64_t x = (uint64_t)m ^ (uint64_t)(m >> 64) ^ len;
    m = (__uint128_t)(x ^ d ^ cid_key[1]) * (cid_key[0] | 1);
    return ((uint64_t)m ^ (uint64_t)(m >> 64)) & cid_mask;
}

static struct conn *conn_of(const uint8_t *data, size_t len) {
    if (!cids || len > NGTCP2_MAX_CIDLEN) return NULL;
    for (struct cid *k = cids[cid_slot(data, len)]; k; k = k->next)
        if (k->len == len && !memcmp(k->data, data, len)) return k->conn;
    return NULL;
}

static bool know(struct conn *c, const ngtcp2_cid *id) {
    if (cid_count >= cid_mask) {
        size_t old = cid_mask + 1, size = old * 2;
        struct cid **more = calloc(size, sizeof *more), **was = cids;
        if (!more) return false;
        cids = more;
        cid_mask = size - 1;
        for (size_t i = 0; i < old; i++)
            for (struct cid *k = was[i], *next; k; k = next) {
                next = k->next;
                size_t at = cid_slot(k->data, k->len);
                k->next = cids[at];
                cids[at] = k;
            }
        free(was);
    }
    struct cid *k = malloc(sizeof *k);
    if (!k) return false;
    k->conn = c;
    k->len = (uint8_t)id->datalen;
    memcpy(k->data, id->data, id->datalen);
    size_t at = cid_slot(k->data, k->len);
    k->next = cids[at];
    cids[at] = k;
    cid_count++;
    return true;
}

static void unknow(struct conn *c, const ngtcp2_cid *id) {
    for (struct cid **p = &cids[cid_slot(id->data, id->datalen)]; *p; p = &(*p)->next) {
        struct cid *k = *p;
        if (k->conn != c || k->len != id->datalen || memcmp(k->data, id->data, k->len)) continue;
        *p = k->next;
        free(k);
        cid_count--;
        return;
    }
}

// ---- when each connection wants to be looked at again: a binary heap

static void heap_put(size_t i, struct conn *c) { heap[i] = c; c->heap = i; }

static void heap_fix(struct conn *c) {
    size_t i = c->heap;
    while (i && heap[(i - 1) / 2]->expiry > c->expiry) { heap_put(i, heap[(i - 1) / 2]); i = (i - 1) / 2; }
    for (;;) {
        size_t kid = 2 * i + 1;
        if (kid >= heap_len) break;
        if (kid + 1 < heap_len && heap[kid + 1]->expiry < heap[kid]->expiry) kid++;
        if (heap[kid]->expiry >= c->expiry) break;
        heap_put(i, heap[kid]);
        i = kid;
    }
    heap_put(i, c);
}

static bool heap_add(struct conn *c) {
    if (heap_len == heap_cap) {
        size_t cap = heap_cap ? heap_cap * 2 : 64;
        struct conn **more = realloc(heap, cap * sizeof *more);
        if (!more) return false;
        heap = more;
        heap_cap = cap;
    }
    c->expiry = UINT64_MAX;
    heap_put(heap_len++, c);
    return true;
}

static void heap_remove(struct conn *c) {
    struct conn *last = heap[--heap_len];
    if (last == c) return;
    heap_put(c->heap, last);
    heap_fix(last);
}

static void arm(void) {
    uint64_t at = heap_len ? heap[0]->expiry : UINT64_MAX;
    // Waking up early once in a while costs less than setting the clock after every packet.
    if (at >= armed) return;
    struct itimerspec t = {0};
    t.it_value.tv_sec = (time_t)(at / 1000000000u);
    t.it_value.tv_nsec = (long)(at % 1000000000u);
    if (!at) t.it_value.tv_nsec = 1;
    timerfd_settime(clock_fd, TFD_TIMER_ABSTIME, &t, NULL);
    armed = at;
}

static void touch(struct conn *c) {
    if (c->dirty) return;
    c->dirty = true;
    c->next_dirty = NULL;
    if (dirty_last) dirty_last->next_dirty = c; else dirty_first = c;
    dirty_last = c;
}

// ---- nghttp3 tells what a client asked

static struct stream *begin(struct conn *c, int64_t id) {
    size_t slot;
    struct stream *s = new_stream(c, id, &slot);
    if (s) nghttp3_conn_set_stream_user_data(c->http, id, s);
    return s;
}

static int on_begin_headers(nghttp3_conn *h, int64_t id, void *user, void *stream) {
    (void)h; (void)stream;
    return begin(user, id) ? 0 : NGHTTP3_ERR_CALLBACK_FAILURE;
}

static bool plain(nghttp3_vec v) {
    for (size_t i = 0; i < v.len; i++) if (v.base[i] <= ' ' || v.base[i] == 0x7f) return false;
    return v.len > 0;
}

static int on_header(nghttp3_conn *h, int64_t id, int32_t token, nghttp3_rcbuf *name, nghttp3_rcbuf *value, uint8_t flags,
                     void *user, void *stream) {
    (void)h; (void)id; (void)flags; (void)user;
    struct stream *s = stream;
    if (!s || s->refuse) return 0;
    nghttp3_vec n = nghttp3_rcbuf_get_buf(name), v = nghttp3_rcbuf_get_buf(value);
    nghttp3_rcbuf **keep = NULL;
    switch (token) {
    case NGHTTP3_QPACK_TOKEN__METHOD: keep = &s->method; break;
    case NGHTTP3_QPACK_TOKEN__PATH: keep = &s->path; break;
    case NGHTTP3_QPACK_TOKEN__AUTHORITY: keep = &s->authority; break;
    case NGHTTP3_QPACK_TOKEN__SCHEME: case NGHTTP3_QPACK_TOKEN__PROTOCOL: return 0;
    // nghttp3 has seen to it that it says the same as `:authority`, where there are both.
    case NGHTTP3_QPACK_TOKEN_HOST: if (s->authority) return 0; keep = &s->authority; break;
    default: break;
    }
    if (keep) {
        // These become the request's first two lines, which a space or a line's end would break up.
        if (v.len > MAX_HEAD || *keep) { s->refuse = v.len > MAX_HEAD ? 431 : 400; return 0; }
        if (!plain(v)) { s->refuse = 400; return 0; }
        nghttp3_rcbuf_incref(value);
        *keep = value;
        return 0;
    }
    if (n.len && n.base[0] == ':') return 0;
    if (token == NGHTTP3_QPACK_TOKEN_CONTENT_LENGTH) s->sized = true;
    size_t need = s->fields_len + n.len + v.len + 4;
    if (need > MAX_HEAD || !grow(&s->fields, &s->fields_cap, need)) { s->refuse = 431; return 0; }
    uint8_t *p = s->fields + s->fields_len;
    memcpy(p, n.base, n.len);
    p += n.len;
    *p++ = ':'; *p++ = ' ';
    if (v.len) memcpy(p, v.base, v.len);
    // nghttp3 lets no line's end through; this makes sure of it, since it would begin another field.
    for (size_t i = 0; i < v.len; i++) if (p[i] == '\r' || p[i] == '\n' || !p[i]) p[i] = ' ';
    p += v.len;
    *p++ = '\r'; *p = '\n';
    s->fields_len = need;
    return 0;
}

static int refuse(struct conn *c, struct stream *s) {
    char code[4];
    snprintf(code, sizeof code, "%d", s->refuse);
    nghttp3_nv nv[] = {{(uint8_t *)":status", (uint8_t *)code, 7, 3, NGHTTP3_NV_FLAG_NONE},
                       {(uint8_t *)"content-length", (uint8_t *)"0", 14, 1, NGHTTP3_NV_FLAG_NONE}};
    drop_request(s);
    s->answered = true;
    return nghttp3_conn_submit_response(c->http, s->id, nv, 2, NULL) ? NGHTTP3_ERR_CALLBACK_FAILURE : 0;
}

// Answers before all of the body is here, and tells the client to keep the rest.
static int refuse_early(struct conn *c, struct stream *s, int code) {
    s->refuse = code;
    int r = ngtcp2_conn_shutdown_stream_read(c->quic, 0, s->id, NGHTTP3_H3_NO_ERROR);
    if (r && r != NGTCP2_ERR_STREAM_NOT_FOUND) return NGHTTP3_ERR_CALLBACK_FAILURE;
    return refuse(c, s);
}

static int on_data(nghttp3_conn *h, int64_t id, const uint8_t *data, size_t n, void *user, void *stream) {
    (void)h;
    struct conn *c = user;
    struct stream *s = stream;
    // What was taken in makes room for more, also when it is only thrown away.
    ngtcp2_conn_extend_max_stream_offset(c->quic, id, n);
    ngtcp2_conn_extend_max_offset(c->quic, n);
    if (!s) return 0;
    s->since = now_ms();
    if (s->refuse) return 0;
    if (s->body_len + n > max_body) return refuse_early(c, s, 413);
    if (!grow(&s->body, &s->body_cap, s->body_len + n)) return refuse_early(c, s, 503);
    memcpy(s->body + s->body_len, data, n);
    s->body_len += n;
    return 0;
}

static int on_end_stream(nghttp3_conn *h, int64_t id, void *user, void *stream) {
    (void)h; (void)id;
    struct conn *c = user;
    struct stream *s = stream;
    if (!s || s->answered) return 0;
    s->whole = true;
    if (!s->refuse && (!s->method || !s->path)) s->refuse = 400;
    if (s->refuse) return refuse(c, s);
    if (queue_len == queue_cap) {
        size_t cap = queue_cap ? queue_cap * 2 : 256;
        uint64_t *more = realloc(queue, cap * sizeof *more);
        if (!more) { s->refuse = 503; return refuse(c, s); }
        queue = more;
        queue_cap = cap;
    }
    queue[queue_len++] = number_of(s, s->next_free);
    return 0;
}

static int on_acked(nghttp3_conn *h, int64_t id, uint64_t n, void *user, void *stream) {
    (void)h; (void)id; (void)user;
    struct stream *s = stream;
    if (!s) return 0;
    s->since = now_ms();
    // `given` counts down from here on: what of the chunk is not confirmed yet.
    while (n && s->first) {
        struct chunk *k = s->first;
        size_t part = n < k->given ? (size_t)n : k->given;
        k->given -= part;
        n -= part;
        if (k->given) break;
        drop_first(s);
    }
    return 0;
}

static int on_http_close(nghttp3_conn *h, int64_t id, uint64_t error, void *user, void *stream) {
    (void)h; (void)id; (void)error; (void)user;
    if (stream) free_stream(stream);
    return 0;
}

static int on_stop_sending(nghttp3_conn *h, int64_t id, uint64_t error, void *user, void *stream) {
    (void)h; (void)stream;
    struct conn *c = user;
    int r = ngtcp2_conn_shutdown_stream_read(c->quic, 0, id, error);
    return r && r != NGTCP2_ERR_STREAM_NOT_FOUND ? NGHTTP3_ERR_CALLBACK_FAILURE : 0;
}

static int on_reset(nghttp3_conn *h, int64_t id, uint64_t error, void *user, void *stream) {
    (void)h; (void)stream;
    struct conn *c = user;
    int r = ngtcp2_conn_shutdown_stream_write(c->quic, 0, id, error);
    return r && r != NGTCP2_ERR_STREAM_NOT_FOUND ? NGHTTP3_ERR_CALLBACK_FAILURE : 0;
}

static int on_consumed(nghttp3_conn *h, int64_t id, size_t n, void *user, void *stream) {
    (void)h; (void)stream;
    struct conn *c = user;
    ngtcp2_conn_extend_max_stream_offset(c->quic, id, n);
    ngtcp2_conn_extend_max_offset(c->quic, n);
    return 0;
}

static void http_random(uint8_t *out, size_t n) { fill_random(out, n); }

static nghttp3_ssize give_body(nghttp3_conn *h, int64_t id, nghttp3_vec *vec, size_t count, uint32_t *flags, void *user, void *stream) {
    (void)h; (void)id; (void)user;
    struct stream *s = stream;
    size_t n = 0;
    if (s->waiting) {
        // What is not handed over yet is at the end of the list, in whole chunks.
        for (struct chunk *k = s->first; k && n < count; k = k->next) {
            if (k->given) continue;
            vec[n].base = k->data;
            vec[n++].len = k->len;
            k->given = k->len;
            s->waiting -= k->len;
        }
    }
    if (!s->waiting && !s->more) *flags |= NGHTTP3_DATA_FLAG_EOF;
    else if (!n) return NGHTTP3_ERR_WOULDBLOCK;
    return (nghttp3_ssize)n;
}

// ---- ngtcp2 tells what a client sent

static int begin_http(struct conn *c) {
    if (c->http) return 0;
    nghttp3_callbacks cb = {
        .acked_stream_data = on_acked, .stream_close = on_http_close, .recv_data = on_data, .deferred_consume = on_consumed,
        .begin_headers = on_begin_headers, .recv_header = on_header, .stop_sending = on_stop_sending,
        .end_stream = on_end_stream, .reset_stream = on_reset, .rand = http_random,
    };
    nghttp3_settings set;
    nghttp3_settings_default(&set);
    set.max_field_section_size = MAX_HEAD;
    set.qpack_max_dtable_capacity = 4096;
    set.qpack_blocked_streams = 100;
    if (ngtcp2_conn_get_streams_uni_left(c->quic) < 3) return -1;
    if (nghttp3_conn_server_new(&c->http, &cb, &set, NULL, c)) return -1;
    nghttp3_conn_set_max_client_streams_bidi(c->http, STREAMS);
    int64_t control, encoder, decoder;
    if (ngtcp2_conn_open_uni_stream(c->quic, &control, NULL) || nghttp3_conn_bind_control_stream(c->http, control)
        || ngtcp2_conn_open_uni_stream(c->quic, &encoder, NULL) || ngtcp2_conn_open_uni_stream(c->quic, &decoder, NULL)
        || nghttp3_conn_bind_qpack_streams(c->http, encoder, decoder)) return -1;
    return 0;
}

static int on_key(ngtcp2_conn *q, ngtcp2_encryption_level level, void *user) {
    (void)q;
    return level == NGTCP2_ENCRYPTION_LEVEL_1RTT && begin_http(user) ? NGTCP2_ERR_CALLBACK_FAILURE : 0;
}

static int on_greeted(ngtcp2_conn *q, void *user) {
    (void)q;
    struct conn *c = user;
    if (!c->greeted) { c->greeted = true; unfinished--; }
    return 0;
}

static int fail_http(struct conn *c, int error);

static int on_stream_data(ngtcp2_conn *q, uint32_t flags, int64_t id, uint64_t offset, const uint8_t *data, size_t n, void *user,
                          void *stream) {
    (void)offset; (void)stream;
    struct conn *c = user;
    if (!c->http) return 0;
    c->since = now_ms();
    nghttp3_ssize used = nghttp3_conn_read_stream2(c->http, id, data, n, flags & NGTCP2_STREAM_DATA_FLAG_FIN,
                                                   ngtcp2_conn_get_timestamp(q));
    if (used < 0) return fail_http(c, (int)used);
    ngtcp2_conn_extend_max_stream_offset(q, id, (uint64_t)used);
    ngtcp2_conn_extend_max_offset(q, (uint64_t)used);
    return 0;
}

static int on_stream_acked(ngtcp2_conn *q, int64_t id, uint64_t offset, uint64_t n, void *user, void *stream) {
    (void)q; (void)offset; (void)stream;
    struct conn *c = user;
    int r = c->http ? nghttp3_conn_add_ack_offset(c->http, id, n) : 0;
    return r ? fail_http(c, r) : 0;
}

static int on_stream_close(ngtcp2_conn *q, uint32_t flags, int64_t id, uint64_t error, void *user, void *stream) {
    (void)stream;
    struct conn *c = user;
    if (!(flags & NGTCP2_STREAM_CLOSE_FLAG_APP_ERROR_CODE_SET)) error = NGHTTP3_H3_NO_ERROR;
    if (c->http) {
        int r = nghttp3_conn_close_stream(c->http, id, error);
        if (r && r != NGHTTP3_ERR_STREAM_NOT_FOUND) return fail_http(c, r);
    }
    // The client may open another in its place.
    if (!ngtcp2_conn_is_local_stream(q, id)) {
        if (ngtcp2_is_bidi_stream(id)) ngtcp2_conn_extend_max_streams_bidi(q, 1);
        else ngtcp2_conn_extend_max_streams_uni(q, 1);
    }
    return 0;
}

static int on_stream_reset(ngtcp2_conn *q, int64_t id, uint64_t size, uint64_t error, void *user, void *stream) {
    (void)q; (void)size; (void)error; (void)stream;
    struct conn *c = user;
    return c->http && nghttp3_conn_shutdown_stream_read(c->http, id) ? NGTCP2_ERR_CALLBACK_FAILURE : 0;
}

static int on_stream_stop(ngtcp2_conn *q, int64_t id, uint64_t error, void *user, void *stream) {
    return on_stream_reset(q, id, 0, error, user, stream);
}

static int on_more_room(ngtcp2_conn *q, int64_t id, uint64_t max, void *user, void *stream) {
    (void)q; (void)max; (void)stream;
    struct conn *c = user;
    return c->http && nghttp3_conn_unblock_stream(c->http, id) ? NGTCP2_ERR_CALLBACK_FAILURE : 0;
}

static void quic_random(uint8_t *out, size_t n, const ngtcp2_rand_ctx *ctx) { (void)ctx; fill_random(out, n); }

static int on_new_cid(ngtcp2_conn *q, ngtcp2_cid *cid, uint8_t *token, size_t len, void *user) {
    (void)q;
    cid->datalen = len;
    fill_random(cid->data, len);
    if (ngtcp2_crypto_generate_stateless_reset_token(token, secret, sizeof secret, cid)) return NGTCP2_ERR_CALLBACK_FAILURE;
    return know(user, cid) ? 0 : NGTCP2_ERR_CALLBACK_FAILURE;
}

static int on_old_cid(ngtcp2_conn *q, const ngtcp2_cid *cid, void *user) { (void)q; unknow(user, cid); return 0; }

static ngtcp2_conn *quic_of(ngtcp2_crypto_conn_ref *ref) { return ((struct conn *)ref->user_data)->quic; }

// ---- connections come and go

static ngtcp2_ccerr reason;  // why the connection at hand has to end

static int fail_http(struct conn *c, int error) {
    (void)c;
    ngtcp2_ccerr_set_application_error(&reason, nghttp3_err_infer_quic_app_error_code(error), NULL, 0);
    return NGTCP2_ERR_CALLBACK_FAILURE;
}

static void free_conn(struct conn *c) {
    while (c->streams) free_stream(c->streams);
    if (c->quic) {
        size_t n = ngtcp2_conn_get_scid(c->quic, NULL);
        ngtcp2_cid *all = calloc(n + 1, sizeof *all);
        if (all) {
            n = ngtcp2_conn_get_scid(c->quic, all);
            for (size_t i = 0; i < n; i++) unknow(c, &all[i]);
            free(all);
        }
        unknow(c, ngtcp2_conn_get_client_initial_dcid(c->quic));
    }
    if (c->dirty) {
        struct conn *before = NULL;
        for (struct conn *d = dirty_first; d != c; d = d->next_dirty) before = d;
        if (before) before->next_dirty = c->next_dirty; else dirty_first = c->next_dirty;
        if (dirty_last == c) dirty_last = before;
    }
    if (c->heap != NONE) heap_remove(c);
    if (!c->greeted) unfinished--;
    if (c->prev) c->prev->next = c->next; else conns = c->next;
    if (c->next) c->next->prev = c->prev;
    conn_count--;
    free(c->last_words);
    if (c->http) nghttp3_conn_del(c->http);
    if (c->quic) ngtcp2_conn_del(c->quic);
    if (c->ssl) { SSL_set_app_data(c->ssl, NULL); SSL_free(c->ssl); }
    if (c->crypto) ngtcp2_crypto_ossl_ctx_del(c->crypto);
    ERR_clear_error();
    free(c);
}

// Sends `len` bytes in datagrams of `size`, the last maybe shorter. False when the socket is full.
static bool put(struct door *d, const uint8_t *data, size_t len, size_t size, const struct sockaddr_storage *to, socklen_t to_len,
                const struct sockaddr_storage *from, uint8_t ecn) {
    struct iovec iov = {(void *)data, len};
    union { char room[CMSG_SPACE(sizeof(struct in6_pktinfo)) + CMSG_SPACE(sizeof(uint16_t)) + CMSG_SPACE(sizeof(int))]; struct cmsghdr h; } u;
    memset(&u, 0, sizeof u);
    struct msghdr m = {.msg_name = (void *)to, .msg_namelen = to_len, .msg_iov = &iov, .msg_iovlen = 1,
                       .msg_control = u.room, .msg_controllen = sizeof u.room};
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    size_t used = 0;
    if (from->ss_family == AF_INET) {
        struct in_pktinfo info = {.ipi_spec_dst = ((const struct sockaddr_in *)from)->sin_addr};
        h->cmsg_level = IPPROTO_IP; h->cmsg_type = IP_PKTINFO; h->cmsg_len = CMSG_LEN(sizeof info);
        memcpy(CMSG_DATA(h), &info, sizeof info);
        used += CMSG_SPACE(sizeof info);
    } else {
        struct in6_pktinfo info = {.ipi6_addr = ((const struct sockaddr_in6 *)from)->sin6_addr};
        h->cmsg_level = IPPROTO_IPV6; h->cmsg_type = IPV6_PKTINFO; h->cmsg_len = CMSG_LEN(sizeof info);
        memcpy(CMSG_DATA(h), &info, sizeof info);
        used += CMSG_SPACE(sizeof info);
    }
    if (ecn) {
        int tos = ecn;
        h = CMSG_NXTHDR(&m, h);
        bool v4 = from->ss_family == AF_INET;
        h->cmsg_level = v4 ? IPPROTO_IP : IPPROTO_IPV6; h->cmsg_type = v4 ? IP_TOS : IPV6_TCLASS; h->cmsg_len = CMSG_LEN(sizeof tos);
        memcpy(CMSG_DATA(h), &tos, sizeof tos);
        used += CMSG_SPACE(sizeof tos);
    }
    if (len > size) {
        uint16_t each = (uint16_t)size;
        h = CMSG_NXTHDR(&m, h);
        h->cmsg_level = SOL_UDP; h->cmsg_type = UDP_SEGMENT; h->cmsg_len = CMSG_LEN(sizeof each);
        memcpy(CMSG_DATA(h), &each, sizeof each);
        used += CMSG_SPACE(sizeof each);
    }
    m.msg_controllen = used;
    ssize_t n;
    do n = sendmsg(d->fd, &m, 0); while (n < 0 && errno == EINTR);
    if (n >= 0) return true;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS) return false;
    if (len > size && (errno == EIO || errno == EINVAL)) {
        // A device that cannot cut it up: one at a time.
        for (size_t at = 0; at < len; at += size)
            put(d, data + at, len - at < size ? len - at : size, size, to, to_len, from, ecn);
    }
    // Anything else is a datagram lost on the way, which QUIC sees to.
    return true;
}

static void watch(struct door *d, bool out) {
    if (d->blocked == out) return;
    d->blocked = out;
    struct epoll_event ev = {.events = EPOLLIN | (out ? EPOLLOUT : 0), .data.ptr = side_tag};
    epoll_ctl(ep, EPOLL_CTL_MOD, d->fd, &ev);
}

// Ends the connection, telling the client why unless it has gone. One that was told is kept for a
// moment, to tell it again if the packet was lost.
static void end_conn(struct conn *c, bool silent) {
    if (silent || stuck.len || ngtcp2_conn_in_closing_period(c->quic) || ngtcp2_conn_in_draining_period(c->quic)) { free_conn(c); return; }
    ngtcp2_path_storage ps;
    ngtcp2_path_storage_zero(&ps);
    ngtcp2_pkt_info pi = {0};
    ngtcp2_ssize n = ngtcp2_conn_write_connection_close(c->quic, &ps.path, &pi, send_room, NGTCP2_MAX_UDP_PAYLOAD_SIZE, &reason, now_ns());
    if (n <= 0) { free_conn(c); return; }
    put(c->door, send_room, (size_t)n, (size_t)n, &c->remote, c->remote_len, &c->local, pi.ecn);
    c->last_words = malloc((size_t)n);
    if (!c->last_words || c->heap == NONE) { free_conn(c); return; }
    memcpy(c->last_words, send_room, (size_t)n);
    c->last_len = (size_t)n;
    while (c->streams) free_stream(c->streams);
    if (c->http) { nghttp3_conn_del(c->http); c->http = NULL; }
    if (!c->greeted) { c->greeted = true; unfinished--; }
    c->expiry = now_ns() + 3 * ngtcp2_conn_get_pto(c->quic);
    heap_fix(c);
}

static void end_for(struct conn *c, int error) {
    if (error == NGTCP2_ERR_DRAINING || error == NGTCP2_ERR_IDLE_CLOSE || error == NGTCP2_ERR_HANDSHAKE_TIMEOUT
        || error == NGTCP2_ERR_DROP_CONN || error == NGTCP2_ERR_CLOSING) { end_conn(c, true); return; }
    if (reason.error_code == 0 && reason.type == NGTCP2_CCERR_TYPE_TRANSPORT) {
        if (error == NGTCP2_ERR_CRYPTO) ngtcp2_ccerr_set_tls_alert(&reason, ngtcp2_conn_get_tls_alert(c->quic), NULL, 0);
        else ngtcp2_ccerr_set_liberr(&reason, error, NULL, 0);
    }
    end_conn(c, false);
}

static bool load_pair(void) {
    struct stat st;
    if (stat(cert_path, &st)) return false;
    SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return false;
    SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION);
    if (SSL_CTX_use_certificate_chain_file(ctx, cert_path) != 1 || SSL_CTX_use_PrivateKey_file(ctx, key_path, SSL_FILETYPE_PEM) != 1
        || SSL_CTX_check_private_key(ctx) != 1) { SSL_CTX_free(ctx); ERR_clear_error(); return false; }
    SSL_CTX_set_mode(ctx, SSL_MODE_RELEASE_BUFFERS);
    SSL_CTX_set_options(ctx, SSL_OP_CIPHER_SERVER_PREFERENCE | SSL_OP_NO_TICKET);
    extern int akhal_h3_pick_alpn(SSL *, const unsigned char **, unsigned char *, const unsigned char *, unsigned int, void *);
    SSL_CTX_set_alpn_select_cb(ctx, akhal_h3_pick_alpn, NULL);
    if (tls) SSL_CTX_free(tls);
    tls = ctx;
    cert_time = st.st_mtim;
    return true;
}

int akhal_h3_pick_alpn(SSL *ssl, const unsigned char **out, unsigned char *out_len, const unsigned char *in, unsigned int n, void *arg) {
    (void)ssl; (void)arg;
    for (unsigned int i = 0; i + 1 <= n && i + 1 + in[i] <= n; i += 1u + in[i])
        if (in[i] == 2 && in[i + 1] == 'h' && in[i + 2] == '3') { *out = in + i + 1; *out_len = 2; return SSL_TLSEXT_ERR_OK; }
    return SSL_TLSEXT_ERR_ALERT_FATAL;
}

static void answer_unknown(struct door *d, const ngtcp2_version_cid *v, size_t len, const struct sockaddr_storage *to, socklen_t to_len,
                           const struct sockaddr_storage *from) {
    // Shorter than what it answers, so that two servers cannot keep each other busy with these.
    if (stuck.len || len < 48) return;
    ngtcp2_cid cid;
    ngtcp2_cid_init(&cid, v->dcid, v->dcidlen);
    uint8_t token[NGTCP2_STATELESS_RESET_TOKENLEN], noise[24];
    if (ngtcp2_crypto_generate_stateless_reset_token(token, secret, sizeof secret, &cid)) return;
    fill_random(noise, sizeof noise);
    ngtcp2_ssize n = ngtcp2_pkt_write_stateless_reset(send_room, 1200, token, noise, sizeof noise);
    if (n > 0) put(d, send_room, (size_t)n, (size_t)n, to, to_len, from, 0);
}

static struct conn *accept_conn(struct door *d, const uint8_t *data, size_t len, ngtcp2_path *path, uint64_t ts) {
    ngtcp2_pkt_hd hd;
    if (ngtcp2_accept(&hd, data, len) || conn_count >= MAX_CONNS || held >= max_held) return NULL;
    const struct sockaddr_storage *to = (void *)path->remote.addr, *from = (void *)path->local.addr;
    ngtcp2_cid original = hd.dcid;
    bool proven = false;
    if (hd.tokenlen && hd.token[0] == NGTCP2_CRYPTO_TOKEN_MAGIC_RETRY2) {
        if (ngtcp2_crypto_verify_retry_token2(&original, hd.token, hd.tokenlen, secret, sizeof secret, hd.version, path->remote.addr,
                                              path->remote.addrlen, &hd.dcid, 10 * NGTCP2_SECONDS, ts)) return NULL;
        proven = true;
    }
    if (!proven && unfinished >= EASY_HANDSHAKES) {
        ngtcp2_cid scid = {.datalen = CID_LEN};
        fill_random(scid.data, CID_LEN);
        uint8_t token[NGTCP2_CRYPTO_MAX_RETRY_TOKENLEN2];
        ngtcp2_ssize t = ngtcp2_crypto_generate_retry_token2(token, secret, sizeof secret, hd.version, path->remote.addr, path->remote.addrlen,
                                                            &scid, &hd.dcid, ts);
        if (t < 0 || stuck.len) return NULL;
        ngtcp2_ssize n = ngtcp2_crypto_write_retry(send_room, NGTCP2_MAX_UDP_PAYLOAD_SIZE, hd.version, &hd.scid, &scid, &hd.dcid, token, (size_t)t);
        if (n > 0) put(d, send_room, (size_t)n, (size_t)n, to, path->remote.addrlen, from, 0);
        return NULL;
    }
    // A certificate that was renewed is taken up by the connections that come after.
    struct stat st;
    if (!stat(cert_path, &st) && (st.st_mtim.tv_sec != cert_time.tv_sec || st.st_mtim.tv_nsec != cert_time.tv_nsec)) load_pair();
    struct conn *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->door = d;
    c->heap = NONE;
    c->since = now_ms();
    memcpy(&c->local, path->local.addr, path->local.addrlen);
    c->local_len = path->local.addrlen;
    memcpy(&c->remote, path->remote.addr, path->remote.addrlen);
    c->remote_len = path->remote.addrlen;
    c->next = conns;
    if (conns) conns->prev = c;
    conns = c;
    conn_count++;
    unfinished++;
    c->ref.get_conn = quic_of;
    c->ref.user_data = c;
    c->ssl = SSL_new(tls);
    if (!c->ssl) goto no;
    SSL_set_app_data(c->ssl, &c->ref);
    SSL_set_accept_state(c->ssl);
    if (ngtcp2_crypto_ossl_configure_server_session(c->ssl) || ngtcp2_crypto_ossl_ctx_new(&c->crypto, c->ssl)) goto no;
    static const ngtcp2_callbacks cb = {
        .recv_client_initial = ngtcp2_crypto_recv_client_initial_cb, .recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb,
        .handshake_completed = on_greeted, .encrypt = ngtcp2_crypto_encrypt_cb, .decrypt = ngtcp2_crypto_decrypt_cb,
        .hp_mask = ngtcp2_crypto_hp_mask_cb, .recv_stream_data = on_stream_data, .acked_stream_data_offset = on_stream_acked,
        .stream_close = on_stream_close, .rand = quic_random, .get_new_connection_id = on_new_cid, .remove_connection_id = on_old_cid,
        .update_key = ngtcp2_crypto_update_key_cb, .stream_reset = on_stream_reset, .extend_max_stream_data = on_more_room,
        .delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb, .delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb,
        .get_path_challenge_data = ngtcp2_crypto_get_path_challenge_data_cb, .stream_stop_sending = on_stream_stop,
        .version_negotiation = ngtcp2_crypto_version_negotiation_cb, .recv_tx_key = on_key,
    };
    ngtcp2_settings set;
    ngtcp2_settings_default(&set);
    set.initial_ts = ts;
    set.token = hd.token;
    set.tokenlen = hd.tokenlen;
    set.token_type = proven ? NGTCP2_TOKEN_TYPE_RETRY : NGTCP2_TOKEN_TYPE_UNKNOWN;
    set.max_window = 6 * 1024 * 1024;
    set.max_stream_window = 1024 * 1024;
    set.handshake_timeout = 10 * NGTCP2_SECONDS;
    ngtcp2_transport_params params;
    ngtcp2_transport_params_default(&params);
    params.initial_max_stream_data_bidi_remote = STREAM_WINDOW;
    params.initial_max_stream_data_uni = 64 * 1024;
    params.initial_max_data = CONN_WINDOW;
    params.initial_max_streams_bidi = STREAMS;
    params.initial_max_streams_uni = 3;
    params.max_idle_timeout = (ngtcp2_duration)idle_ms * NGTCP2_MILLISECONDS;
    params.stateless_reset_token_present = 1;
    params.active_connection_id_limit = 7;
    // The kernel would hand another worker the datagrams of a client that moved.
    params.disable_active_migration = 1;
    params.original_dcid = original;
    params.original_dcid_present = 1;
    if (proven) { params.retry_scid = hd.dcid; params.retry_scid_present = 1; }
    ngtcp2_cid scid = {.datalen = CID_LEN};
    fill_random(scid.data, CID_LEN);
    if (ngtcp2_crypto_generate_stateless_reset_token(params.stateless_reset_token, secret, sizeof secret, &scid)) goto no;
    if (ngtcp2_conn_server_new(&c->quic, &hd.scid, &scid, path, hd.version, &cb, &set, &params, NULL, c)) goto no;
    ngtcp2_conn_set_tls_native_handle(c->quic, c->crypto);
    if (!heap_add(c) || !know(c, &scid) || !know(c, &hd.dcid)) goto no;
    return c;
no:
    free_conn(c);
    return NULL;
}

static void take_in(struct door *d, const uint8_t *data, size_t len, ngtcp2_path *path, uint8_t ecn, uint64_t ts) {
    ngtcp2_version_cid v;
    int r = ngtcp2_pkt_decode_version_cid(&v, data, len, CID_LEN);
    const struct sockaddr_storage *to = (void *)path->remote.addr, *from = (void *)path->local.addr;
    if (r == NGTCP2_ERR_VERSION_NEGOTIATION) {
        if (stuck.len || len < NGTCP2_MAX_UDP_PAYLOAD_SIZE) return;
        const uint32_t ours[] = {NGTCP2_PROTO_VER_V1};
        uint8_t any;
        fill_random(&any, 1);
        ngtcp2_ssize n = ngtcp2_pkt_write_version_negotiation(send_room, 1200, any, v.scid, v.scidlen, v.dcid, v.dcidlen, ours, 1);
        if (n > 0) put(d, send_room, (size_t)n, (size_t)n, to, path->remote.addrlen, from, 0);
        return;
    }
    if (r) return;
    struct conn *c = conn_of(v.dcid, v.dcidlen);
    if (!c) {
        if (!v.version) { answer_unknown(d, &v, len, to, path->remote.addrlen, from); return; }
        c = accept_conn(d, data, len, path, ts);
        if (!c) return;
    }
    if (c->last_words) {
        // Ever more seldom, for a client that does not listen.
        if (!stuck.len && !(++c->asked & (c->asked - 1))) put(d, c->last_words, c->last_len, c->last_len, to, path->remote.addrlen, from, 0);
        return;
    }
    ngtcp2_ccerr_default(&reason);
    ngtcp2_pkt_info pi = {.ecn = ecn};
    r = ngtcp2_conn_read_pkt(c->quic, path, &pi, data, len, ts);
    if (r) { end_for(c, r); return; }
    touch(c);
}

static void receive(struct door *d) {
    struct mmsghdr m[RECV_COUNT];
    struct iovec iov[RECV_COUNT];
    struct sockaddr_storage from[RECV_COUNT];
    union { char room[256]; struct cmsghdr h; } u[RECV_COUNT];
    for (int round = 0; round < RECV_ROUNDS; round++) {
        for (int i = 0; i < RECV_COUNT; i++) {
            iov[i] = (struct iovec){recv_room + (size_t)i * DATAGRAM, DATAGRAM};
            m[i].msg_hdr = (struct msghdr){.msg_name = &from[i], .msg_namelen = sizeof from[i], .msg_iov = &iov[i], .msg_iovlen = 1,
                                           .msg_control = u[i].room, .msg_controllen = sizeof u[i].room};
        }
        int n = recvmmsg(d->fd, m, RECV_COUNT, 0, NULL);
        if (n <= 0) return;
        uint64_t ts = now_ns();
        for (int i = 0; i < n; i++) {
            size_t len = m[i].msg_len, size = len;
            uint8_t ecn = 0;
            struct sockaddr_storage local = d->at;
            for (struct cmsghdr *h = CMSG_FIRSTHDR(&m[i].msg_hdr); h; h = CMSG_NXTHDR(&m[i].msg_hdr, h)) {
                if (h->cmsg_level == SOL_UDP && h->cmsg_type == UDP_GRO) { int g; memcpy(&g, CMSG_DATA(h), sizeof g); if (g > 0) size = (size_t)g; }
                else if (h->cmsg_level == IPPROTO_IP && h->cmsg_type == IP_TOS) ecn = *CMSG_DATA(h) & 3;
                else if (h->cmsg_level == IPPROTO_IPV6 && h->cmsg_type == IPV6_TCLASS) { int t; memcpy(&t, CMSG_DATA(h), sizeof t); ecn = t & 3; }
                else if (h->cmsg_level == IPPROTO_IP && h->cmsg_type == IP_PKTINFO) {
                    struct in_pktinfo info;
                    memcpy(&info, CMSG_DATA(h), sizeof info);
                    ((struct sockaddr_in *)&local)->sin_addr = info.ipi_addr;
                } else if (h->cmsg_level == IPPROTO_IPV6 && h->cmsg_type == IPV6_PKTINFO) {
                    struct in6_pktinfo info;
                    memcpy(&info, CMSG_DATA(h), sizeof info);
                    ((struct sockaddr_in6 *)&local)->sin6_addr = info.ipi6_addr;
                }
            }
            ngtcp2_path path = {{(struct sockaddr *)&local, d->at_len}, {(struct sockaddr *)&from[i], m[i].msg_hdr.msg_namelen}, NULL};
            for (size_t at = 0; at < len; at += size)
                take_in(d, recv_room + (size_t)i * DATAGRAM + at, len - at < size ? len - at : size, &path, ecn, ts);
        }
        if (n < RECV_COUNT) return;
    }
}

// Writes one packet: what QUIC has to say, and as much of the answers as fits.
static ngtcp2_ssize write_one(ngtcp2_conn *q, ngtcp2_path *path, ngtcp2_pkt_info *pi, uint8_t *out, size_t room, ngtcp2_tstamp ts, void *user) {
    struct conn *c = user;
    for (;;) {
        nghttp3_vec vec[16];
        int64_t id = -1;
        int fin = 0;
        nghttp3_ssize count = 0;
        if (c->http && ngtcp2_conn_get_max_data_left(q)) {
            count = nghttp3_conn_writev_stream(c->http, &id, &fin, vec, 16);
            if (count < 0) return fail_http(c, (int)count);
        }
        ngtcp2_ssize taken = -1;
        uint32_t flags = NGTCP2_WRITE_STREAM_FLAG_MORE | (fin ? NGTCP2_WRITE_STREAM_FLAG_FIN : 0);
        ngtcp2_ssize n = ngtcp2_conn_writev_stream(q, path, pi, out, room, &taken, flags, id, (const ngtcp2_vec *)vec, (size_t)count, ts);
        if (n < 0) {
            if (n == NGTCP2_ERR_STREAM_DATA_BLOCKED) { nghttp3_conn_block_stream(c->http, id); continue; }
            if (n == NGTCP2_ERR_STREAM_SHUT_WR) { nghttp3_conn_shutdown_stream_write(c->http, id); continue; }
            if (n == NGTCP2_ERR_WRITE_MORE) {
                int r = nghttp3_conn_add_write_offset(c->http, id, (size_t)taken);
                if (r) return fail_http(c, r);
                continue;
            }
            return n;
        }
        if (taken >= 0) {
            int r = nghttp3_conn_add_write_offset(c->http, id, (size_t)taken);
            if (r) return fail_http(c, r);
        }
        return n;
    }
}

// Sends what the connection has. False when the socket took no more.
static bool send_conn(struct conn *c) {
    uint64_t ts = now_ns();
    ngtcp2_ccerr_default(&reason);
    bool all = true;
    for (int turn = 0;; turn++) {
        if (turn == TURNS) { touch(c); break; }
        ngtcp2_path_storage ps;
        ngtcp2_path_storage_zero(&ps);
        ngtcp2_pkt_info pi = {0};
        size_t size = 0, room = ngtcp2_conn_get_send_quantum(c->quic), one = ngtcp2_conn_get_max_tx_udp_payload_size(c->quic);
        if (room > 65000) room = 65000;
        if (room < one) room = one;
        ngtcp2_ssize n = ngtcp2_conn_write_aggregate_pkt(c->quic, &ps.path, &pi, send_room, room, &size, write_one, ts);
        if (n < 0) { end_for(c, (int)n); return true; }
        if (!n) break;
        if (!size) size = (size_t)n;
        const struct sockaddr_storage *to = (void *)ps.path.remote.addr, *from = (void *)ps.path.local.addr;
        if (!put(c->door, send_room, (size_t)n, size, to, ps.path.remote.addrlen, from, pi.ecn)) {
            // The bytes are in `send_room`, which nothing uses before they have gone.
            stuck.len = (size_t)n; stuck.size = size; stuck.door = c->door; stuck.ecn = pi.ecn;
            memcpy(&stuck.to, to, ps.path.remote.addrlen);
            stuck.to_len = ps.path.remote.addrlen;
            memcpy(&stuck.from, from, ps.path.local.addrlen);
            watch(c->door, true);
            touch(c);
            all = false;
            break;
        }
        // Less than there was room for: congestion control, or nothing left.
        if ((size_t)n + one <= room && (size_t)n < room - one) break;
    }
    c->expiry = ngtcp2_conn_get_expiry(c->quic);
    if (c->dirty && all) c->expiry = 0;
    heap_fix(c);
    return all;
}

static bool unstick(void) {
    if (!stuck.len) return true;
    if (!put(stuck.door, send_room, stuck.len, stuck.size, &stuck.to, stuck.to_len, &stuck.from, stuck.ecn)) return false;
    stuck.len = 0;
    watch(stuck.door, false);
    return true;
}

// ---- what Akhal calls

static bool h3_load(const char *cert, const char *key) {
    if (ngtcp2_crypto_ossl_init()) return false;
    cert_path = strdup(cert);
    key_path = strdup(key);
    fill_random(secret, sizeof secret);
    return cert_path && key_path && load_pair();
}

static int h3_bind(const char *host, uint16_t port) {
    char service[6];
    snprintf(service, sizeof service, "%u", port);
    struct addrinfo hint = {.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV | AI_PASSIVE, .ai_socktype = SOCK_DGRAM}, *at;
    if (getaddrinfo(host, service, &hint, &at)) return -1;
    int fd = socket(at->ai_family, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), on = 1, big = 4 * 1024 * 1024;
    if (fd < 0) { freeaddrinfo(at); return -1; }
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on);
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
    setsockopt(fd, SOL_UDP, UDP_GRO, &on, sizeof on);
    // QUIC finds out itself how large a packet the path takes, for which none may be cut up on the way.
    int probe = IP_PMTUDISC_PROBE;
    if (at->ai_family == AF_INET) {
        setsockopt(fd, IPPROTO_IP, IP_PKTINFO, &on, sizeof on);
        setsockopt(fd, IPPROTO_IP, IP_RECVTOS, &on, sizeof on);
        setsockopt(fd, IPPROTO_IP, IP_MTU_DISCOVER, &probe, sizeof probe);
    } else {
        probe = IPV6_PMTUDISC_PROBE;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof on);
        setsockopt(fd, IPPROTO_IPV6, IPV6_RECVPKTINFO, &on, sizeof on);
        setsockopt(fd, IPPROTO_IPV6, IPV6_RECVTCLASS, &on, sizeof on);
        setsockopt(fd, IPPROTO_IPV6, IPV6_MTU_DISCOVER, &probe, sizeof probe);
    }
    int r = bind(fd, at->ai_addr, at->ai_addrlen);
    freeaddrinfo(at);
    if (r) { int why = errno; close(fd); errno = why; return -1; }
    return fd;
}

static bool h3_start(int fd, int epoll, void *tag, size_t body, size_t most, int64_t request, int64_t idle) {
    ep = epoll;
    side_tag = tag;
    max_body = body;
    max_held = most;
    request_ms = request;
    idle_ms = idle;
    fill_random((uint8_t *)cid_key, sizeof cid_key);
    cid_mask = 1023;
    cids = calloc(cid_mask + 1, sizeof *cids);
    recv_room = malloc((size_t)RECV_COUNT * DATAGRAM);
    send_room = malloc(DATAGRAM);
    clock_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    struct door *d = &doors[door_count++];
    d->fd = fd;
    d->at_len = sizeof d->at;
    struct epoll_event ev = {.events = EPOLLIN, .data.ptr = tag};
    return cids && recv_room && send_room && clock_fd >= 0 && !getsockname(fd, (struct sockaddr *)&d->at, &d->at_len)
        && !epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) && !epoll_ctl(ep, EPOLL_CTL_ADD, clock_fd, &ev);
}

static void h3_ready(void) {
    for (int i = 0; i < door_count; i++) receive(&doors[i]);
    uint64_t ticks;
    if (read(clock_fd, &ticks, sizeof ticks) > 0) armed = UINT64_MAX;
    uint64_t ts = now_ns();
    while (heap_len && heap[0]->expiry <= ts) {
        struct conn *c = heap[0];
        if (c->last_words) { free_conn(c); continue; }
        bool due = c->expiry != 0;
        c->expiry = UINT64_MAX;
        heap_fix(c);
        ngtcp2_ccerr_default(&reason);
        int r = due ? ngtcp2_conn_handle_expiry(c->quic, ts) : 0;
        if (r) end_for(c, r); else touch(c);
    }
}

static uint64_t h3_next(size_t *len) {
    while (queue_at < queue_len) {
        uint64_t number = queue[queue_at++];
        struct stream *s = stream_of(number);
        if (!s || !s->method) continue;
        size_t n = nghttp3_rcbuf_get_buf(s->method).len + nghttp3_rcbuf_get_buf(s->path).len + sizeof " HTTP/1.1\r\nHost: \r\n\r\n"
            + (s->authority ? nghttp3_rcbuf_get_buf(s->authority).len : 0) + s->fields_len + s->body_len;
        if (!s->sized && s->body_len) {
            char line[48];
            n += (size_t)snprintf(line, sizeof line, "Content-Length: %zu\r\n", s->body_len);
        }
        *len = n;
        return number;
    }
    queue_at = queue_len = 0;
    return 0;
}

static uint8_t *add(uint8_t *p, const void *b, size_t n) { if (n) memcpy(p, b, n); return p + n; }

static void h3_take(uint64_t number, uint8_t *out) {
    struct stream *s = stream_of(number);
    if (!s) return;
    nghttp3_vec m = nghttp3_rcbuf_get_buf(s->method), t = nghttp3_rcbuf_get_buf(s->path);
    uint8_t *p = add(out, m.base, m.len);
    *p++ = ' ';
    p = add(p, t.base, t.len);
    p = add(p, " HTTP/1.1\r\nHost: ", 17);
    if (s->authority) { nghttp3_vec a = nghttp3_rcbuf_get_buf(s->authority); p = add(p, a.base, a.len); }
    p = add(p, "\r\n", 2);
    p = add(p, s->fields, s->fields_len);
    if (!s->sized && s->body_len) p += sprintf((char *)p, "Content-Length: %zu\r\n", s->body_len);
    p = add(p, "\r\n", 2);
    add(p, s->body, s->body_len);
    drop_request(s);
    s->taken = true;
}

static bool append(struct stream *s, const uint8_t *body, size_t n) {
    if (!n) return true;
    struct chunk *k = malloc(sizeof *k + n);
    if (!k) return false;
    k->next = NULL;
    k->len = n;
    k->given = 0;
    memcpy(k->data, body, n);
    if (s->last) s->last->next = k; else s->first = k;
    s->last = k;
    s->waiting += n;
    held += sizeof *k + n;
    return true;
}

static void h3_answer(uint64_t number, int code, uint8_t *lines, size_t n, const uint8_t *body, size_t len, bool bodiless, bool more) {
    struct stream *s = stream_of(number);
    if (!s || s->answered) return;
    struct conn *c = s->conn;
    nghttp3_nv nv[64];
    char status[4];
    snprintf(status, sizeof status, "%d", code);
    nv[0] = (nghttp3_nv){(uint8_t *)":status", (uint8_t *)status, 7, 3, NGHTTP3_NV_FLAG_NONE};
    size_t count = 1;
    for (size_t at = 0; at < n && count < 64;) {
        uint8_t *end = memchr(lines + at, '\r', n - at), *colon;
        if (!end) break;
        colon = memchr(lines + at, ':', (size_t)(end - lines) - at);
        // What only means something to an HTTP/1.1 connection may not be sent here.
        size_t name = colon ? (size_t)(colon - (lines + at)) : 0;
        bool hop = (name == 10 && !strncasecmp((char *)lines + at, "connection", 10))
            || (name == 10 && !strncasecmp((char *)lines + at, "keep-alive", 10)) || (name == 7 && !strncasecmp((char *)lines + at, "upgrade", 7))
            || (name == 17 && !strncasecmp((char *)lines + at, "transfer-encoding", 17));
        if (colon && !hop) {
            uint8_t *v = colon + 1;
            while (v < end && *v == ' ') v++;
            for (uint8_t *b = lines + at; b < colon; b++) if (*b >= 'A' && *b <= 'Z') *b |= 0x20;
            nv[count++] = (nghttp3_nv){lines + at, v, (size_t)(colon - (lines + at)), (size_t)(end - v), NGHTTP3_NV_FLAG_NONE};
        }
        at = (size_t)(end - lines) + 2;
    }
    s->answered = true;
    s->more = more;
    s->since = now_ms();
    nghttp3_data_reader reader = {give_body};
    bool whole = append(s, body, bodiless ? 0 : len);
    if (!whole || nghttp3_conn_submit_response(c->http, s->id, nv, count, bodiless || (!more && !len) ? NULL : &reader))
        ngtcp2_conn_shutdown_stream(c->quic, 0, s->id, NGHTTP3_H3_INTERNAL_ERROR);
    touch(c);
}

static void h3_write(uint64_t number, const uint8_t *body, size_t len, bool more) {
    struct stream *s = stream_of(number);
    if (!s) return;
    struct conn *c = s->conn;
    if (!append(s, body, len)) { ngtcp2_conn_shutdown_stream(c->quic, 0, s->id, NGHTTP3_H3_INTERNAL_ERROR); touch(c); return; }
    s->more = more;
    s->since = now_ms();
    nghttp3_conn_resume_stream(c->http, s->id);
    touch(c);
}

static uint64_t h3_ahead(uint64_t number) {
    struct stream *s = stream_of(number);
    return s ? s->waiting : UINT64_MAX;
}

static void h3_flush(void) {
    if (!unstick()) return;
    // Those that want another turn are at the end of the list, and get it when the clock rings.
    struct conn *last = dirty_last;
    while (dirty_first) {
        struct conn *c = dirty_first;
        bool end = c == last;
        dirty_first = c->next_dirty;
        if (!dirty_first) dirty_last = NULL;
        c->dirty = false;
        if ((!c->last_words && !send_conn(c)) || end) break;
    }
    arm();
}

static void h3_tick(void) {
    int64_t now = now_ms();
    for (size_t i = 0; i < slot_count; i++) {
        struct stream *s = slots[i];
        // The application may take its time; the client may not, to ask or to read the answer.
        if (!s->conn || (s->whole && !s->answered) || (s->more && !s->waiting) || now - s->since <= request_ms) continue;
        struct conn *c = s->conn;
        s->since = now;
        ngtcp2_conn_shutdown_stream(c->quic, 0, s->id, NGHTTP3_H3_REQUEST_INCOMPLETE);
        touch(c);
    }
    for (struct conn *c = conns, *next; c; c = next) {
        next = c->next;
        // Pings keep a connection from being idle to QUIC, and not to us.
        if (c->last_words || c->streams || now - c->since <= idle_ms) continue;
        ngtcp2_ccerr_default(&reason);
        ngtcp2_ccerr_set_application_error(&reason, NGHTTP3_H3_NO_ERROR, NULL, 0);
        end_conn(c, false);
    }
    h3_flush();
}

static const struct akhal_h3 ops = {
    .load = h3_load, .bind = h3_bind, .start = h3_start, .ready = h3_ready, .next = h3_next, .take = h3_take,
    .answer = h3_answer, .write = h3_write, .ahead = h3_ahead, .flush = h3_flush, .tick = h3_tick,
};

void akhal_h3_enable(void) { akhal_h3_register(&ops, sizeof ops); }
