# Roadmap

## Goal

The fastest web framework that is still pleasant to write in: Express-style routes, middleware and
context, with first place on [HttpArena](https://www.http-arena.com) as the measure. The entry
is proposed and not merged. Its second run there, on 64 cores (2026-12-30), against the published
results with engines left out:

| Test | Akhal | Place |
|---|---:|---:|
| baseline | 4,292,776 requests/s | 1 of 172 |
| async | 3,004,391 requests/s | 1 of 164 |
| connections-1m | 27.7 µs of CPU per request | 4 of 71 |
| baseline over HTTP/3 | 6,504,743 requests/s | 5 of 38 |
| json, any shape | 373,978 requests/s | 6 of 38 |
| baseline over HTTP/2, 256 connections | 14,860,994 requests/s | 7 of 73 |
| static files over HTTP/3 | 750,108 requests/s | 7 of 37 |
| 8gbit | 45.8 µs of CPU per request | 17 of 160 |
| static files over TLS | 847,272 requests/s | 18 of 102 |
| static files over HTTP/2, 1,024 connections | 768,813 requests/s | 20 of 71 |

Two things changed after the first run: how static files are answered (14, below), and `json`, which
used `akhal.Document` and now uses `std.json.Value`, as the review asked. That cost it a quarter of its
speed, 502,119 requests/s before, and four places.

The protocol suites, from the same run:

| Suite | Result |
|---|---|
| Http11Probe | 170 of 170 |
| h2spec 2.6.0 | 144 of 145 |
| autobahn-testsuite 25.10.1 | 244 of 244 |
| h3spec 0.1.15 | 76 of 81 |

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

9. **WebSocket, HTTP/2 and gRPC**, over the same connections and the same handlers.
10. **Bodies that are read, not only carried.** Forms, multipart, JSON shape checks and inflating, each
    with a limit. HttpArena's resilience suite went from 33 of 37 to 39 of 43.
11. **Handlers that wait for more than timers.** `c.fetch`, `c.task` with helper processes, and
    responses streamed piece by piece, server-sent events included.
12. **HTTP/3**, as the optional package `akhal_h3` over ngtcp2, nghttp3 and OpenSSL. h3spec 0.1.15
    passes 76 of the 81 checks it runs. The five it does not pass are about server push and malformed
    frames on the control stream, which nghttp3 reads and Akhal never sees.
13. **Materials for language models**: a guide to the whole API, a skill, and one text file with
    everything. A model that knew nothing of Akhal wrote an application from them alone, and what it
    stumbled over was corrected.

14. **What the 64-core machine showed.** On HttpArena's own hardware (2026-12-30) the entry came first
    of about 170 on baseline and on async, second on json, and near the top on WebSocket. It
    also came 64th of 71 on static files over HTTP/2, which no small machine had shown: each answer
    looked its file up by path, and 64 processes held each other up over the same directory entries.
    Files are kept open now and asked after by descriptor, once for all requests that arrived together.
    With six workers an answer went from 18.6 µs to 6.9 µs. Over HTTP/2, header fields that answers
    repeat take a byte each: 59 bytes for a small answer became 23. The second run measured both:

    | requests/s | First run | Second run |
    |---|---:|---:|
    | static files over HTTP/2, 1,024 connections | 45,601 (64 of 71) | 768,813 (20 of 71) |
    | static files over TLS | 48,188 (91 of 102) | 847,272 (18 of 102) |
    | baseline over HTTP/2, 256 connections | 12,880,179 (12 of 73) | 14,860,994 (7 of 73) |

## Next

- **HttpArena**: the entry is proposed as
  [a pull request](https://github.com/http-arena/HttpArena/pull/2230). A new framework enters as
  `experimental`, which the leaderboard hides by default.
- **Static files over HTTP/2** at half the speed of the leaders, which pass 1.5 million requests/s on the
  same 64 cores.
- **Memory per held connection**, 1.89 KB against 1.55 KB for the least.
- **Request bodies read as they arrive**, for uploads larger than memory.
- **Streaming gRPC calls**, and messages from one WebSocket to another.
- **1.0**: a stable API, once Blood itself is stable enough to promise one. A 0.x tag marks a
  milestone, not a promise.
