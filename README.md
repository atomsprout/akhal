# Akhal

An Express-style HTTP framework for [Blood](https://github.com/anomalyco/blood), built for speed:
HTTP/1.1, HTTP/2, WebSocket, gRPC and TLS 1.3, from one `serve`.

> **Prototype.** Blood is pre-alpha and Akhal is young: APIs will change, and neither belongs in
> production yet. Linux only.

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

The name is from the Akhal-Teke, a horse breed known for speed and endurance.

## Install

You need Linux, [Blood 0.0.26](https://github.com/anomalyco/blood/releases/tag/v0.0.26), clang, and
some headers:

```sh
apt install libssl-dev liburing-dev libdeflate-dev
```

Add Akhal to your `package.blood`, with the full hash of a commit as `rev`, and run
`blood pkg lock`. The grants are for the packages Akhal itself uses.

```blood
Package {
    name: "hello"
    toolchain: "0.0.26"
    deps: [Dep {
        name: "akhal"
        source: .Git { url: "https://github.com/atomsprout/akhal.git", rev: "FULL_COMMIT_HASH" }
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

Build for speed with `blood build hello.main -o hello --opt 3 --lto full`.

## Guide

**Routes.** `app.get`, `post`, `put`, `patch`, `delete`, or `app.on(method, path, handler)`.
`{name}` is a parameter and a last `*rest` takes the rest of the path. A `GET` route also answers
`HEAD`. `app.mount("/api", other)` adds another `Routes` under a prefix. Unknown paths get 404 and
wrong methods 405 with `Allow`.

**Middleware** is a handler that calls `c.next()`. `app.wrap(f)` puts it around the routes
registered after it. Not calling `next` answers the request on the spot.

**The request**

| | |
|---|---|
| `c.method()`, `c.path()`, `c.raw_query()` | as sent |
| `c.param("id")`, `c.query("q")` | decoded, `Option<str>` |
| `c.param_i64("id")`, `c.query_i64("n")` | `Option<i64>` |
| `c.header("accept")` | in any letter case |
| `c.raw_param("id")`, `c.raw_query_value("q")` | as sent, undecoded bytes |
| `c.body()` | bytes, with chunked coding removed |
| `c.json<State, T>()` | the body as `T`, or as a `std.json.Value` |
| `c.document()` | the body as an `akhal.Document` |

**The response**

| | |
|---|---|
| `c.text(200, s)`, `c.number(200, n)` | plain text |
| `c.send(200, value)` | JSON |
| `c.send_document(200, move doc)` | an `akhal.Document` as JSON |
| `c.bytes(200, "image/png", b)` | anything else |
| `c.set("Name", "value")`, `c.set_status(201)` | headers and status |
| `c.close_after()` | close the connection afterwards |
| `c.status()` | the status set so far |

Akhal writes `Date`, `Content-Length`, `Content-Type` and `Connection` itself.

**JSON of any shape.** `akhal.Document` is for JSON without a type to bind it to. Values are numbers
that start at 0, the root:

```blood
let doc: akhal.Document = try { c.document()? } catch {
    std.json.Bad { .. } => { c.text(400, "not JSON"); return },
}
if doc.get(0, "count") is .Some(x) { doc.set_i64(x, (doc.as_i64(x) ?? 0) + 1) }
c.send_document(200, move doc)
```

`doc.kind(x)` says what a value is, `doc.len(x)` how many members an array or object has,
`doc.at(x, i)` and `doc.key(x, i)` reach the `i`th of them, and `doc.get(x, "k")` an object's member
by name. `as_i64`, `as_f64`, `as_bool` and `as_str` read a value, `set_i64`, `set_f64`, `set_bool`,
`set_str` and `set_null` replace one, and `swap(x, i, j)` and `reverse(x, from, to)` reorder an
array. `Document.new()` and `doc.parse(bytes)?` build one outside a handler, `doc.to_json()` and
`doc.write(mut out)` write it.

It reads, replaces, swaps and reverses values, but does not add or remove them yet. Its memory
serves the next request, so reading, reordering and writing HttpArena's documents takes about 30% less
CPU per request than with a `std.json.Value`.

**Waiting.** `c.after(250, then)` runs the handler `then` on the same request 250 ms later, and the
worker serves others meanwhile. Code after `c.next()` in middleware runs before the wait. Timers
are the only thing to wait for so far: a call that blocks, blocks its whole worker.

**HTTP/2.** A connection that opens with HTTP/2's preface is served as HTTP/2, on any port and
with no setting to turn on: cleartext h2 ("prior knowledge") works where HTTP/1.1 does. Over TLS,
a port offers HTTP/2 in the handshake when it is listed with `h2`:

```blood
o.listen = [akhal.Listen { port: 8443, tls: true, h2: true }, akhal.Listen { port: 8082 }]
```

Handlers do not change: a request is turned into the HTTP/1.1 head it stands for, so routes,
parameters, middleware and `Ctx` behave the same whichever version carried it. Akhal keeps the
streams, HPACK and the flow control windows to itself. `Routes.ws` is HTTP/1.1 only.

**Routing.** `app.get`, `.post`, `.put`, `.patch`, `.delete` and `.options` take a path with
`{name}` and `*rest`; a `HEAD` is answered by the route's `GET`, without the body.

**Static files.** `app.files("/static", "/var/www")` answers from a directory, with the type the
file's name says and the `.br` or `.gz` beside it where the client takes one. What a worker has
read it keeps, and it looks at the file's size and the time of its last change on every request, so
replacing a file changes the next answer. A path may hold letters, digits, `.`, `-`, `_` and `/`
alone, and no segment of it may be `.` or `..`.

**WebSocket.** `app.ws("/ws", handler)` answers the upgrade itself and then runs `handler` once
per message:

```blood
fn echo(mut c: akhal.Ctx<State>) { c.echo_message() }
```

`c.message()` is the payload, unmasked and joined if it came in fragments, `c.message_is_text()`
tells text from binary, `c.send_message(true, bytes)` sends one, and `c.echo_message()` sends it
back with the opcode it arrived with. Akhal answers pings and the close handshake, and refuses a
request to the route that is no upgrade with 426. The middleware around the route runs for neither
the upgrade nor the messages.

**gRPC.** `app.rpc("/package.Service/Method", handler)` answers a unary call over HTTP/2. The
handler reads the message by field number and writes its answer the same way:

```blood
fn get_sum(mut c: akhal.Ctx<State>) {
    c.put_i64(1, (c.field_i64(1) ?? 0) + (c.field_i64(2) ?? 0))
}
```

`c.field_i64`, `c.field_str` and `c.field_bytes` give an `Option`, and `c.put_i64` and `c.put_bytes`
write a field; a string is written with `put_bytes`. Akhal carries the framing, the content type
and the trailers, whose status is always 0. Streaming calls are not supported.

**Bodies from strangers.** `akhal.form_fields(body, max)` reads a form, `akhal.multipart_count(body,
akhal.multipart_boundary(kind), max)` counts a multipart body's parts, and
`akhal.json_shape_ok(body, max_depth, max_digits)` says whether JSON is worth parsing; each stops
at the limit it is given. `inflate_body` in `akhal.Options` lets a `gzip` or `deflate` request body
inflate to that many bytes.

**Compression.** `app.wrap(akhal.compress)` sends text and JSON as gzip to clients that accept it.

**HTTPS.** Set `tls_port`, `cert` and `key` in `akhal.Options`. OpenSSL does the TLS.

**Tests** need no socket. `akhal.build(state, routes)?` gives a `Ctx`, and
`c.exchange("GET / HTTP/1.1\r\nHost: a\r\n\r\n")` returns the raw response.

**State.** There is one worker process per CPU, and each has its own copy of the state. Data that
requests share belongs in a database.

**Options** and their defaults: `host` 0.0.0.0, `port` 8080, `workers` one per CPU, `max_body`
1 MiB, `inflate_body` 0 (compressed bodies stay as they came), `idle_ms` 75,000, `request_ms` 30,000,
`backlog` 4096, `max_held` 384 MiB, `engine` `.Auto`. A worker that holds more than `max_held` closes
the connections that hold the most. `.Auto` takes
io_uring where the kernel has it and epoll otherwise; `.Epoll` asks for epoll. `serve` fails with
an `akhal.ServeError` it cannot start, and `build` with an `http.RouteConflict` when two routes
match the same requests.

**Limits.** A path takes up to `akhal.MAX_PARAMS` parameters (16), a JSON document
`akhal.MAX_NESTING` levels (512), and a body `akhal.MAX_BODY` bytes (1 MiB) unless `max_body` says
otherwise. `akhal.parse_i64(bytes)` reads a whole number the way the `_i64` accessors do.

## How it works

- Every worker has its own listener (`SO_REUSEPORT`) and event loop, and is pinned to its CPU when
  there is one worker for each.
- Connections, HTTPS included, run on io_uring on Linux 6.1 or newer, and on epoll where the kernel
  lacks it or forbids it, as Docker does by default.
- A handler that traps ends its worker and drops that worker's connections. The supervisor starts
  another.

Missing: HTTP/3, streaming bodies and streaming gRPC calls, database drivers that do not block, and
platforms other than Linux. The [roadmap](docs/ROADMAP.md) says what comes next.

## Develop

```sh
blood test
blood run hello.main
blood build live.main -o live && python3 tests/server_test.py ./live
ENGINE=epoll python3 tests/server_test.py ./live
blood build arena.main -o arena && python3 httparena/test.py ./arena
```

`src/` is the framework, `native/` the C it calls, `examples/hello` a small application, `bench/`
the comparison below, `httparena/` an entry for [HttpArena](https://www.http-arena.com) that
has not been submitted, and `site/` the project's site, made from this README and the roadmap by
`site/build.sh`, which needs Node.js.

## Speed

Median of 3 rounds of 2 seconds, one CPU for the server, three for wrk, 256 connections, on a
4-CPU cloud VM (2026-12-29):

| requests/s | Akhal, io_uring | Akhal, epoll | ntex 4.13 | Gin 1.13 |
|---|---:|---:|---:|---:|
| `GET`, router and one middleware | 159,760 | 146,944 | 135,690 | 45,448 |
| `GET`, `POST` and chunked `POST` | 150,778 | 148,963 | 132,781 | 41,696 |
| JSON, 20 items | 123,086 | 97,623 | 97,467 | 25,397 |

Rounds differ by 10% and sometimes 30% on this machine, so small differences mean nothing. With a new connection for every request io_uring is no faster than epoll.
The numbers do not compare with those of HttpArena, which uses 64 cores.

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
