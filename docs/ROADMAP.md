# Roadmap

## Goal

The fastest web framework that is still pleasant to write in: Express-style routes, middleware and
context, with first place on [HttpArena](https://www.http-arena.com) as the measure. The project has
no HttpArena result yet. Its validation passes on Akhal when run locally: 81 checks, none failed.

Against entries of HttpArena on a 4-CPU VM, one CPU for the server: server CPU time per request in
µs, median of 3 to 7 runs of 2 seconds (2026-12-29). A dash is a test the entry does not take. Runs
differ by 10% and more, and the leaderboard's 64-core machine may order them differently.

Much of the spread is the VM: the same arithmetic on one CPU is about 1.5 times slower for seconds
at a time while another CPU is busy, most likely because the host's cores are shared. It slows every
entry, so compare many short, interleaved runs. json-tls is measured that way: the lower quartile of
12 runs each.

| | Akhal | zix | cinatra | blood-http-tuned | ntex |
|---|---:|---:|---:|---:|---:|
| baseline | 6.0 | 4.7 | 7.8 | 5.9 | 7.0 |
| limited-conn | 6.9 | 7.0 | 10.6 | 8.2 | 8.9 |
| async | 10.3 | – | 16.6 | 11.2 | 13.7 |
| json | 73.1 | – | 91.9 | 68.4 | 173 |
| json-comp | 32.2 | 43.1 | 37.3 | – | 34.4 |
| json-tls | 17.4 | 17.4 | 13.7 | 14.0 | 19.3 |
| 8gbit | 49.5 | – | 56.2 | 58.6 | 64.1 |
| latency-10k | 15.4 | 14.8 | 14.9 | 14.1 | 21.9 |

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

## Next

1. **Optimise further.** Candidates:
   - fewer copies between the ring, OpenSSL and the send buffer for large TLS bodies;
   - writing JSON of a known type, which json-tls and json-comp measure: of 15.9 µs per json-tls
     request, 7.0 are spent in the handler and the framework, mostly on JSON, 6.1 in the kernel and
     2.1 in OpenSSL;
   - short connections, where io_uring is no faster than epoll today.
2. **Submit to HttpArena**, on hold for now, and read the result on its 64-core machine. A new
   framework enters as `experimental`, which the leaderboard hides by default, and Blood being a
   pre-release makes the entry `tuned`.

## Later

- Handlers that wait for more than timers: database drivers and outgoing requests that do not block.
- Streaming bodies, static files and WebSocket.
- HTTP/2, then HTTP/3.
- A stable API and tagged releases, once Blood itself is stable enough to promise them.
