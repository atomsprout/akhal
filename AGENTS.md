# Working on Akhal

For writing an application *with* Akhal, read `docs/GUIDE.md` and `skills/akhal/SKILL.md` instead.

Akhal is written in Blood 0.0.26, with C under `native/`. It builds on Linux only: on another system,
work in a container with the packages the README lists.

| | |
|---|---|
| `src/app.blood` | `Routes`, and the table they are compiled into |
| `src/ctx.blood` | `Ctx`: the request read and the response set |
| `src/wire.blood` | one HTTP/1.1 connection's bytes to requests, handlers and responses; no sockets |
| `src/h2.blood`, `hpack.blood`, `h2_tables.blood` | HTTP/2, which turns a stream into an HTTP/1.1 head |
| `src/ws.blood`, `grpc.blood`, `files.blood`, `compress.blood`, `bodies.blood`, `document.blood` | one feature each |
| `src/ask.blood`, `wait.blood`, `stream.blood` | `fetch`, `task`, `after`; requests that wait; streamed bodies |
| `src/server.blood`, `ring.blood` | processes, connections and the two event loops |
| `src/sys.blood` | the C functions, declared |
| `native/akhal.c`, `ring.c` | sockets and TLS; io_uring |
| `native/side.c` | requests to other servers, and helper processes |
| `h3/`, `src/h3.blood`, `native/h3.h` | HTTP/3: the optional package, the core's side of it, and the table between them |
| `src/*_tests.blood` | unit tests, without sockets |
| `tests/` | tests of running servers |
| `httparena/` | the HttpArena entry; `image/` pins the published commit it is built from |
| `bench/` | comparisons, and the cost of each layer |
| `site/` | akhal.dev, made from the Markdown here by `site/build.sh` |

## Testing a change

```sh
blood check && blood test
blood build live.main -o live && python3 tests/server_test.py ./live && ENGINE=epoll python3 tests/server_test.py ./live
for e in hello notes login upload events; do blood build $e.main -o out/$e; done; python3 tests/examples_test.py out
blood build arena.main -o arena && python3 httparena/test.py ./arena   # Ubuntu 26.04
```

`tests/h3_test.py` needs ngtcp2, nghttp3 and aioquic, which Ubuntu 26.04 has: `blood build live_h3.main -o
live_h3 && python3 tests/h3_test.py ./live_h3`.

Run them all: the two engines share little below `feed`, and a change to one is often missing in the
other. A container needs `--security-opt seccomp=unconfined`, or everything runs on epoll. CI runs the
same on every push.

## Rules

- A handler is `fn(mut Ctx<S>)` and can do no I/O. What needs some becomes an `Ask`, or is done by
  Akhal after the chain, as files are.
- Nothing may block in a worker. `Ctx` is one for each worker: what belongs to a connection is swapped
  in and out by `digest`, and what belongs to a waiting request by `lift` and `go_on`. A new field has to
  be in the right one of them, and cleared in `reset`.
- Bytes from the network have a limit before they have a buffer.
- The path of a small `GET` allocates nothing. Measure it before and after a change there, with
  interleaved runs: one machine differs from itself by 10%.
- `native/h3.h` and `h3/native/h3.h` are one file twice, because a package gets no file of another.
- Public items have a doc comment, and an entry in `docs/GUIDE.md`. Comments say why.
- `httparena/image/package.lock` names a pushed commit. Change it only after pushing.
