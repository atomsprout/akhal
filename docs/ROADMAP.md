# Roadmap

## Goal

The fastest web framework that is still pleasant to write in: Express-style routes, middleware and
context, with first place on [HttpArena](https://www.http-arena.com) as the measure. The project has
no HttpArena result yet. Its validation passes on Akhal when run locally: 162 checks, none failed,
over the twenty profiles the entry takes, the TLS section's certificate rotation included.

The protocol suites, run locally through HttpArena's own `spec.sh`:

| Suite | Result |
|---|---|
| Http11Probe | 170 of 170 |
| h2spec 2.6.0 | 144 of 145 |
| autobahn-testsuite 25.10.1 | 244 of 244 |

Its resilience suite, forty-three attacks in a four-gigabyte box: 39 of 43, nothing killed for
memory and nothing crashed. Eight are `degraded`, where the liveness request does not get in while
twenty thousand connections are held.

The one h2spec check Akhal does not pass is an invalid HTTP/2 preface, which Akhal answers with an
HTTP/1.1 status because the port it arrives on serves HTTP/1.1 as well.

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

Over HTTP/2, against ntex-h2, the one entry here that takes those profiles (2026-12-30, three
interleaved runs of 3 seconds each, 256 connections of 100 streams):

| | Akhal | ntex-h2 |
|---|---:|---:|
| baseline-h2, over TLS | 1.21 | 1.54 |
| baseline-h2c | 1.08 | – |
| json-h2c | 5.26 | – |
| unary-grpc | 1.81 | – |

A dash here is a profile ntex-h2 answered nothing on in this setup, not one it does not take.

The two million-scale profiles are cut to the 64th of the bench host that one CPU is:
latency-1m at 15,625 requests a second over 1,024 connections, connections-1m with 15,625
connections held, each sending a request every four seconds. Every entry held every connection and
kept the rate. Neither shows what only a million connections would, such as a table that cannot
grow.

Against the frameworks that lead HttpArena's columns, measured the same way (lower quartile of 6
interleaved runs, 2026-12-30):

| | Akhal | cinatra | httparena-io_uring | corten | ruvel | necronomicon |
|---|---:|---:|---:|---:|---:|---:|
| baseline | 5.8 | 7.3 | 6.2 | 8.5 | 11.8 | 5.1 |
| limited-conn | 6.3 | 9.4 | 7.4 | 9.6 | 12.6 | 8.7 |
| async | 9.6 | 16.1 | 24.5 | 14.9 | 14.4 | 12.2 |
| json | 72.1 | 94.5 | – | 156.1 | – | 122.9 |
| json-comp | 30.5 | 36.0 | 33.8 | 38.6 | – | 37.0 |
| json-tls | 12.5 | 11.9 | ✗ | 13.7 | – | 15.1 |
| 8gbit | 44.0 | 51.0 | ✗ | 54.3 | 53.1 | 44.3 |
| latency-10k | 13.2 | 13.0 | 12.7 | 13.8 | 15.8 | 12.6 |
| latency-1m, scaled | 10.4 | 11.5 | 12.8 | 12.7 | 14.0 | 10.7 |
| connections-1m, scaled | 33.5 | 34.4 | – | 39.6 | 40.8 | 31.7 |
| connections-1m, bytes per connection | 1,892 | 4,557 | – | 7,077 | 13,571 | 1,549 |

Akhal, cinatra and necronomicon were measured again after the changes below; the three columns on
the right are from the first run, and httparena-io_uring and ruvel take fewer of these tests. The
two scaled rows are the median of 3 to 4 runs, cut to one CPU as above. A cross (✗) is a test the
entry takes but did not answer here: httparena-io_uring's TLS port stalled. Akhal costs least or
ties in six of the eight throughput tests; json-tls is the one it is behind, by 0.6 µs. The p99 of
latency-1m is left out: the same binary measured 313 µs and 2,331 µs on this VM in one set of runs,
so it says nothing here. necronomicon still holds a connection in less memory: 1.55 KB against
Akhal's 1.89 KB.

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
7. **Fewer copies in the HttpArena entry.** The handler copied each product's strings into the page
   it sent; the items are lent to it now, moved and not copied: 12.9 µs to 12.3 µs on json-tls.
8. **Less memory per held connection.** 2.30 KB to 1.89 KB, by keeping 512 receive buffers on the
   ring instead of 2,048: the kernel writes a small request into the front of a buffer, so one page
   of each is resident whichever size the set is. No profile measured slower.

## Next

Each release adds what one more of HttpArena's protocol families needs. The board scores each family
on its own and adds them up for the overall composite, where a family an entry does not serve counts
nothing; the order follows the weight a family carries against the work it takes. The 0.1 releases
cover HTTP/1.1 and what builds on its connections and on HTTP/2; 0.2 adds QUIC. A 0.x tag marks a
milestone, not a promise of a stable API.

### 0.1.0: first on HTTP/1.1

The ten HTTP/1.1 profiles that count for frameworks, whose weights add up to 7.

1. **Memory per held connection**, now 1.89 KB against 1.55 KB for the least, which counts for a
   quarter of connections-1m, where CPU and latency are level with the first. The ring's receive
   buffers were the larger part of it and are 512 now, not 2,048; what is left is mostly the
   multishot receive each connection keeps in the kernel. Resting idle connections in epoll to
   give that up was tried and taken back: it cost memory and tail latency instead of saving them.
2. **json-tls**, 0.6 µs behind cinatra, down from 1.8 µs now that the entry no longer copies the
   products. The kernel and OpenSSL take about 8 µs of the 12.5 together, so what is left to win
   is small.
3. **Other candidates**: fewer copies between the ring, OpenSSL and the send buffer for large TLS
   bodies, and the per-request cost when requests come one at a time, as in latency-1m and
   connections-1m.
4. **Submit to HttpArena**: pin the image to the final commit and read the result on its 64-core
   machine. A new framework enters as `experimental`, which the leaderboard hides by default, and
   Blood being a pre-release makes the entry `tuned`.
5. **The site** at https://akhal.dev, and a guide in the README that covers the whole API.

Done when the entry is merged into HttpArena with every validation check passing.

### 0.1.1: WebSocket

Three profiles of weight 1 each: echo, pipelined echo and echo over short-lived connections. In:
`Routes.ws` answers the upgrade itself and its handler runs once per message, over the same
connections and io_uring engine as the requests, so several frames are read from one receive and
their replies sent in one write. The three profiles pass validation.

### 0.1.2: HTTP/2

Four profiles of weight 1 each, the largest family after HTTP/1.1, and what gRPC is built on:
baseline over TLS, static files over TLS, and baseline and JSON over cleartext h2c. The protocol
is in: frames and streams, HPACK with its dynamic table and Huffman code, flow control on the
connection and on each stream, ALPN on the ports that ask for it, and prior-knowledge h2c on any
port. A request is turned into the HTTP/1.1 head it stands for, so handlers, routing and
middleware are the same whichever version carried it. `Routes.files` serves the static profiles.
Done when the four profiles pass validation and the numbers are in the comparison.

### 0.1.3: gRPC

Two profiles, unary calls over cleartext h2 and over TLS. In: `Routes.rpc` takes a method, and the
handler reads the call's message and writes its answer by field number, so no handler touches
protobuf bytes. Akhal carries the framing, `application/grpc`, and the trailers that end the
stream, which HTTP/2 learned to send for it. Both profiles pass validation.

### 0.1.4: bodies that are read, not only carried ✅

No profile, and six of HttpArena's resilience attacks: all of them send a body to `POST /parse`, a
route that reads what it is given rather than echoing it, and an entry without one is not measured
on them. With it, the suite counts all forty-three attacks for Akhal as it does for the entries at
the top, and the score went from 33 of 37 to **39 of 43**.

What the route is asked to survive, and so what Akhal brings, each with the cap that makes it safe
rather than the feature that makes it dangerous:

| Attack | The body | What answers it |
|---|---|---|
| decompression-bomb | `Content-Encoding: gzip`, a few megabytes that inflate to gigabytes | inflating with a cap on the inflated size, not on the compressed one |
| decomp-codec-bypass | the same under `deflate` | every codec capped, not only the one that was thought of |
| hashdos | a form of many thousands of keys | a parser whose cost does not grow with collisions, and a cap on the field count |
| json-nesting-bomb | brackets nested thousands deep | a depth cap, and no recursion that the stack pays for |
| json-bignum | one numeric literal of thousands of digits | a cap on a number's length, and no arbitrary-precision path to fall into |
| multipart-flood | tens of thousands of tiny parts | a cap on the part count, and on the whole body |

A body over the cap is answered, not held: 413 and the connection kept. A body longer than
`Options.max_body` is now read and dropped, up to 64 MiB of it, so its sender hears that 413 on a
connection that is still there rather than being cut off while it writes -- which is what a client
sees when a server answers and closes mid-upload.

Akhal gained `akhal.form_fields`, `akhal.multipart_count`, `akhal.json_shape_ok` and
`Options.inflate_body`, the room a compressed request body may be given; 0, the default, leaves such
a body as it arrived, because a server inflates what a client sends only where it means to.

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
