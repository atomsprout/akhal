# Roadmap

## Goal

The fastest web framework that is still pleasant to write in: Express-style routes, middleware and
context, with first place on [HttpArena](https://www.http-arena.com) as the measure. The project has
no HttpArena result yet. Its validation passes on Akhal when run locally: 81 checks, none failed.

Against entries of HttpArena on a 4-CPU VM, one CPU for the server: server CPU time per request in
µs, median of 3 to 7 runs of 2 seconds (2026-12-29). A dash is a test the entry does not take. Runs
differ by 10% and more, and the leaderboard's 64-core machine may order them differently.

Of these, only cinatra and ntex are frameworks, the kind Akhal is ranked with: zix and blood-http are
engines, ranked apart. On HttpArena's published results cinatra, in the top ten of most framework
columns, is the closest reference. The leaders differ by test: httparena-io_uring and valk on
baseline, viltrum on limited-conn and async, cinatra on json and latency-1m, corten on json-tls, ruvel
on latency-10k.

The VM also exaggerates some gaps. Against zix on baseline, nearly all of Akhal's extra 1.2 µs is
the kernel waking the load generator after a response, which costs far more here than on the bench
host: there zix leads blood-http-tuned, about Akhal's equal on this VM, by 3% where this VM shows 24%.

Much of the spread is the VM: the same arithmetic on one CPU is about 1.5 times slower for seconds
at a time while another CPU is busy, most likely because the host's cores are shared. It slows every
entry, so compare many short, interleaved runs. The three JSON tests are measured that way: the
lower quartile of 12 runs each.

| | Akhal | zix | cinatra | blood-http-tuned | ntex |
|---|---:|---:|---:|---:|---:|
| baseline | 6.0 | 4.7 | 7.8 | 5.9 | 7.0 |
| limited-conn | 6.9 | 7.0 | 10.6 | 8.2 | 8.9 |
| async | 10.3 | – | 16.6 | 11.2 | 13.7 |
| json | 73.8 | – | 94.0 | 69.2 | 163.7 |
| json-comp | 31.9 | 42.2 | 35.1 | – | 32.8 |
| json-tls | 13.2 | 16.8 | 12.3 | 11.7 | 16.1 |
| 8gbit | 49.5 | – | 56.2 | 58.6 | 64.1 |
| latency-10k | 15.4 | 14.8 | 14.9 | 14.1 | 21.9 |
| latency-1m, scaled | 10.7 | 10.6 | 11.0 | 9.5 | 14.9 |
| connections-1m, scaled | 32.8 | 32.9 | 30.1 | 30.3 | 39.2 |
| connections-1m, bytes per connection | 2,293 | 9,829 | 4,563 | 1,560 | 7,046 |

The two million-scale profiles are cut to the 64th of the bench host that one CPU is:
latency-1m at 15,625 requests a second over 1,024 connections, connections-1m with 15,625
connections held, each sending a request every four seconds. Every entry held every connection and
kept the rate. Neither shows what only a million connections would, such as a table that cannot
grow.

Against the frameworks that lead HttpArena's columns, measured the same way (lower quartile of 6
interleaved runs, 2026-12-30):

| | Akhal | cinatra | httparena-io_uring | corten | ruvel | necronomicon |
|---|---:|---:|---:|---:|---:|---:|
| baseline | 6.1 | 7.6 | 6.2 | 8.5 | 11.8 | 5.7 |
| limited-conn | 6.3 | 10.3 | 7.4 | 9.6 | 12.6 | 9.2 |
| async | 9.0 | 15.8 | 24.5 | 14.9 | 14.4 | 11.6 |
| json | 77.8 | 101.0 | – | 156.1 | – | 125.8 |
| json-comp | 32.9 | 36.6 | 33.8 | 38.6 | – | 37.5 |
| json-tls | 13.9 | 12.1 | ✗ | 13.7 | – | 12.7 |
| 8gbit | 46.6 | 51.4 | ✗ | 54.3 | 53.1 | 48.4 |
| latency-10k | 12.5 | 12.2 | 12.7 | 13.8 | 15.8 | 12.0 |
| latency-1m, scaled | 11.0 | 12.2 | 12.8 | 12.7 | 14.0 | 10.9 |
| latency-1m, scaled: p99 µs | 383 | 420 | 401 | 471 | 1,800 | 1,546 |
| connections-1m, scaled | 34.9 | 35.0 | – | 39.6 | 40.8 | 33.5 |
| connections-1m, bytes per connection | 2,295 | 4,563 | – | 7,077 | 13,571 | 1,550 |

The two scaled rows are the median of 4 runs, cut to one CPU as above. A cross (✗) is a test the
entry takes but did not answer here: httparena-io_uring's TLS port stalled. Akhal costs least in
five of the eight throughput tests and has the lowest p99 on latency-1m; json-tls is the one it is
clearly behind, and baseline, latency-10k and both scaled CPU rows are within the spread of runs.
necronomicon holds a connection in less memory: 1.6 KB against Akhal's 2.3 KB.

## Done

1. **Prototype.** Router, middleware, typed JSON, one worker process per CPU, TLS, supervisor.
2. **io_uring engine.** Multishot accept and receive with shared buffers; epoll as the fallback.
3. **HttpArena application.** Routes for all ten scored HTTP/1.1 profiles, waiting requests,
   response compression, and the container image. See [`httparena/`](../httparena).
4. **First optimisation round.** Server CPU time per request, before and after:

   | | Before | After |
   |---|---:|---:|
   | JSON, 40 items, compressed | 44.7 µs | 25.8 µs |
   | JSON, 40 items, over TLS | 19.9 µs | 16.1 µs |
   | JSON document of any shape | 89.9 µs | 73.4 µs, 63.0 µs with mimalloc |
   | Echo of 10 KB over TLS | 16.3 µs | 15.9 µs, a tie |
   | Small `GET` | 6.3 µs | 6.4 µs, a tie |

   HTTPS moved to io_uring. Compression moved from brotli to gzip by libdeflate at level 1: bodies
   are about 12% larger than with brotli, in half the compression time.

5. **JSON of any shape.** `akhal.Document` keeps a document in flat buffers that are used again:
   124 µs before, 73 µs after on HttpArena's documents. What is left is mostly mispredicted branches,
   which depend on the documents; fewer calls, fewer branches and PGO gained nothing measurable.
6. **JSON encoded once.** The room for a response followed the size of the last one, so a larger
   value after a smaller one was encoded twice, as were 86% of those in the order json-tls asks for
   them. The room now shrinks slowly: json-tls went from 15.1 µs to 12.7 µs.

## Next

Each release adds what one more of HttpArena's protocol families needs. The board scores each family
on its own and adds them up for the overall composite, where a family an entry does not serve counts
nothing; the order follows the weight a family carries against the work it takes. The 0.1 releases
cover HTTP/1.1 and what builds on its connections and on HTTP/2; 0.2 adds QUIC. A 0.x tag marks a
milestone, not a promise of a stable API.

### 0.1.0: first on HTTP/1.1

The ten HTTP/1.1 profiles that count for frameworks, whose weights add up to 7.

1. **Memory per held connection**, 2.3 KB against 1.6 KB for the least, which counts for a quarter
   of connections-1m, where CPU and latency are level with the first.
2. **json-tls**, the one test where the leading frameworks cost clearly less. The entry no longer
   copies the products (12.9 to 12.3 µs, after the table above was measured); measure it again in
   the container before going further, since the kernel and OpenSSL take about 8 µs together.
3. **Other candidates**: fewer copies between the ring, OpenSSL and the send buffer for large TLS
   bodies, and the per-request cost when requests come one at a time, as in latency-1m and
   connections-1m.
4. **Submit to HttpArena**: pin the image to the final commit and read the result on its 64-core
   machine. A new framework enters as `experimental`, which the leaderboard hides by default, and
   Blood being a pre-release makes the entry `tuned`.
5. **The site** at https://akhal.dev, and a guide in the README that covers the whole API.

Done when the entry is merged into HttpArena with every validation check passing.

### 0.1.1: WebSocket

Three profiles of weight 1 each: echo, pipelined echo and echo over short-lived connections. A
WebSocket starts as an HTTP/1.1 request, so the connections and the io_uring engine carry over.
Needs the upgrade handshake, framing in both directions, ping, pong and close, and routes for it in
the same style as the others.

### 0.1.2: HTTP/2

Four profiles of weight 1 each, the largest family after HTTP/1.1, and what gRPC is built on:
baseline over TLS, static files over TLS, and baseline and JSON over cleartext h2c. Needs ALPN on
the TLS port, prior-knowledge h2c, frames and streams, flow control, HPACK, and static files.

### 0.1.3: gRPC

Two profiles, unary calls over cleartext h2 and over TLS. Needs protobuf encoding, unary calls, and
gRPC's status codes and trailers on top of HTTP/2.

### 0.2.0: HTTP/3

Two profiles, baseline and static files over QUIC. Last because QUIC is the most work for the
least weight: its own transport over UDP, loss recovery and congestion control, and TLS 1.3 inside
it.

## Later

- Handlers that wait for more than timers: database drivers and outgoing requests that do not
  block. HttpArena ranks its database profiles on a board of their own, outside the composite.
- The gateway profiles, which build on HTTP/2 and HTTP/3.
- Streaming bodies.
- 1.0: a stable API, once Blood itself is stable enough to promise one.
