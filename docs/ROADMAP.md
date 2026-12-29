# Roadmap

## Goal

The fastest web framework that is still pleasant to write in: Express-style routes, middleware and
context, with first place on [HttpArena](https://www.http-arena.com) as the measure. The project has
no HttpArena result yet, and Akhal has not been compared directly with zix, which leads the baseline
test among engines, or with cinatra, which leads the HTTP/1.1 composite among frameworks.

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

## Next

1. **Submit to HttpArena** and read the result on its 64-core machine. A new framework enters as
   `experimental`, which the leaderboard hides by default, and Blood being a pre-release makes the
   entry `tuned`. Its validation has not been run on Akhal yet.
2. **Optimise what that result shows to be behind.** Candidates:
   - fewer copies between the ring, OpenSSL and the send buffer for large TLS bodies;
   - parsing JSON of any shape with fewer allocations;
   - short connections, where io_uring is no faster than epoll today.

## Later

- Handlers that wait for more than timers: database drivers and outgoing requests that do not block.
- Streaming bodies, static files and WebSocket.
- HTTP/2, then HTTP/3.
- A stable API and tagged releases, once Blood itself is stable enough to promise them.
