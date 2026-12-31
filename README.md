# Akhal

An Express-style HTTP framework for [Blood](https://github.com/anomalyco/blood), built for speed:
HTTP/1.1, HTTP/2, HTTP/3, WebSocket, server-sent events, gRPC and TLS 1.3, from one `serve`.

> **Prototype.** Blood is pre-alpha and Akhal is young: APIs will change, and neither belongs in
> production yet. Linux only.

![How Akhal is built: six protocols reach one worker process per CPU, where every request becomes one context and passes the router, the middleware and the handler](docs/architecture.svg)

```blood
namespace hello

struct State { visits: u64 }

fn server_name(mut c: akhal.Ctx<State>) {
    c.set("Server", "akhal")
    c.next()
}

fn hello(mut c: akhal.Ctx<State>) {
    c.state.visits += 1
    let name: str = c.param("name") ?? "you"
    c.text(200, "hello $name\n")
}

pub fn main() -> u8 {
    let app: akhal.Routes<State> = akhal.routes()
    app.wrap(server_name)
    app.get("/hello/{name}", hello)
    provide { std.sys.Host, akhal.Native } {
        try { akhal.serve(State { visits: 0 }, app)?; 0 } catch {
            e => { std.sys.Stdio.eprintln("$e"); 1 },
        }
    }
}
```

The name is from the Akhal-Teke, a horse breed known for speed and endurance, and often thought to be the
"blood-sweating" horse of Han China.

## Install

You need Linux, [Blood 0.0.26](https://github.com/anomalyco/blood/releases/tag/v0.0.26), clang, lld and
some headers. On Ubuntu 24.04:

```sh
apt install clang-18 lld-18 git libssl-dev liburing-dev libdeflate-dev
ln -s /usr/bin/clang-18 /usr/local/bin/clang; ln -s /usr/bin/ld.lld-18 /usr/local/bin/ld.lld
```

Make a directory with this `package.blood` and the program above as `main.blood`. The grants are for the
packages Akhal itself uses.

```blood
Package {
    name: "hello"
    toolchain: "0.0.26"
    deps: [Dep {
        name: "akhal"
        source: .Git { url: "https://github.com/atomsprout/akhal.git", tag: "v0.2.0" }
        allow_ffi: true
        caps: [.Clock, .Fs, .Net, .Process, .Random, .Scheduler]
    }]
    grants: [
        Grant { via: ["akhal", "http"], caps: [.Clock, .Fs, .Net, .Process, .Random, .Scheduler] }
        Grant { via: ["akhal", "http", "schedule"], caps: [.Clock] }
        Grant { via: ["akhal", "http", "tls"], caps: [.Fs] }
        Grant { via: ["akhal", "http", "tls.io"], caps: [.Fs, .Net] }
    ]
}
```

```sh
blood pkg lock          # writes package.lock, with the exact commit
blood run hello.main    # then: curl localhost:8080/hello/ada
blood test
blood build hello.main -o hello --opt 3 --lto full   # for speed
```

With another package, such as Blood's own `bsqlite`, `deps` gets one more line, and `grants` stays as it
is: `Dep { name: "bsqlite", source: .Blood, caps: [.Clock, .Fs, .Stdio] }`.

On a Mac, work in a Linux container: Akhal does not run on macOS.

## Learn it

- **[The guide](docs/GUIDE.md)** covers the whole of Akhal.
- **[Running it](docs/DEPLOY.md)**: containers, systemd, TLS.
- **Examples**, whole applications with their tests:
  [`hello`](examples/hello/main.blood), routes, middleware and JSON ·
  [`notes`](examples/notes/main.blood), a JSON API over SQLite ·
  [`login`](examples/login/main.blood), passwords and sessions ·
  [`upload`](examples/upload/main.blood), files from a form ·
  [`events`](examples/events/main.blood), server-sent events, a WebSocket and requests to other servers ·
  [`deploy`](examples/deploy/Dockerfile), a container image.

## Write it with an AI

A model has seen little Blood and no Akhal, so give it the documentation:

- <https://akhal.dev/llms-full.txt> is the guide, the examples and the traps of the language in one
  text file, and <https://akhal.dev/llms.txt> the index of it.
- [`skills/akhal`](skills/akhal/SKILL.md) is a skill for coding agents. For Claude Code, copy the
  directory to `.claude/skills/akhal` in your project.

## How it works

- Every worker is a process with its own listeners (`SO_REUSEPORT`) and event loop, pinned to its CPU
  when there is one worker for each. Nothing is shared and nothing is locked.
- Connections, HTTPS included, run on io_uring on Linux 6.1 or newer, and on epoll where the kernel
  lacks it or forbids it, as Docker does by default.
- HTTP/3 is an optional package, `akhal_h3`, over ngtcp2 and nghttp3. Without it nothing links them.
- A handler that waits leaves the worker's context, and costs no thread. What blocks runs in helper
  processes.
- A handler that traps ends its worker and drops that worker's connections. The supervisor starts
  another.

Missing: streaming gRPC calls, request bodies read as they arrive, messages from one WebSocket to
another, and platforms other than Linux. The [roadmap](docs/ROADMAP.md) says what comes next.

## Develop

[`AGENTS.md`](AGENTS.md) says how the repository is laid out and how to test a change.

## Speed

On the 64 cores of [HttpArena](https://www.http-arena.com), against its published results, engines left
out (2026-12-30):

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

The run was made for [the pull request](https://github.com/http-arena/HttpArena/pull/2230) that proposes
the entry, which is not merged, so the leaderboard does not show it. It is the second run. In the first,
static files over HTTP/2 came 64th with 45,601 requests/s, before they were kept open. `json` came 2nd
with 502,119, when it read its documents with `akhal.Document`; it now uses Blood's standard library,
which is slower.

The rest of this section is from our own machines. Median of 3 rounds of 2 seconds, one CPU for the server, three for wrk, 256 connections, on a
4-CPU cloud VM (2026-12-29):

| requests/s | Akhal, io_uring | Akhal, epoll | ntex 4.13 | Gin 1.13 |
|---|---:|---:|---:|---:|
| `GET`, router and one middleware | 159,760 | 146,944 | 135,690 | 45,448 |
| `GET`, `POST` and chunked `POST` | 150,778 | 148,963 | 132,781 | 41,696 |
| JSON, 20 items | 123,086 | 97,623 | 97,467 | 25,397 |

Rounds differ by 10% and sometimes 30% on this machine, so small differences mean nothing. With a new connection for every request io_uring is no faster than epoll.
The numbers do not compare with those of HttpArena.

Server CPU time per request for other work, median of 5 rounds of 1 second, on io_uring:

| | µs |
|---|---:|
| JSON, 40 items, gzip | 25.8 |
| JSON, 40 items, over TLS | 16.1 |
| Echo of 10 KB over TLS | 15.9 |
| HttpArena's JSON documents of any shape, 12.8 KB on average, read, reordered and written (with mimalloc) | 73.1 |

Everything Akhal does in user space for a small `GET` takes about 105 ns, with 1 route or 500 and
with 0 middleware or 10 (`bench/layers`). A request over a socket takes about 6,000 ns, nearly
all of it in the kernel.

To repeat it, build `bench.main` with `--opt 3 --lto full`, build `bench/ntex` and `bench/gin`,
and pass the binaries to `bench/run.sh ROUNDS SECONDS name=path ...`.

## License

[MIT](LICENSE)
