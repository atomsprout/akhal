# The guide

Everything Akhal does for an application, one piece at a time. The [examples](../examples) are whole
applications that run, each with its tests.

## Routes

```blood
let app: akhal.Routes<State> = akhal.routes()
app.get("/users/{id}", read_user)
app.post("/users", create_user)
app.on(.Head, "/ping", ping)
app.get("/docs/*page", docs)
```

There are `get`, `post`, `put`, `patch`, `delete` and `options`, and `on` for any method. `{name}` is
one segment of the path, or a part of one as in `{id}.json`, and a last `*rest` takes what is left. A
`GET` route also answers `HEAD`, without the body. An unknown path is a 404, and a known one with
another method a 405 with `Allow`.

`app.mount("/api", other)` adds the routes of another `Routes` under a prefix, behind the middleware
`app` has so far. That is how a group of routes gets middleware of its own:

```blood
let api: akhal.Routes<State> = akhal.routes()
api.wrap(signed_in_only)
api.get("/me", me)
app.mount("/api", api)
```

## Handlers

A handler is `fn(mut akhal.Ctx<State>)`. It reads the request from its `Ctx`, answers through it, and
returns nothing. It **cannot do I/O itself**: a function given to `app.get` may not have a `needs`. It
asks for what it wants and names the handler that goes on with the answer; see
[Waiting](#waiting).

**The request**

| | |
|---|---|
| `c.method()`, `c.path()`, `c.raw_query()` | as sent; the last two are bytes |
| `c.param("id")`, `c.query("q")` | decoded, `Option<str>` |
| `c.param_i64("id")`, `c.query_i64("n")` | `Option<i64>`; `None` as well when it is no whole number |
| `c.header("accept")` | `Option<str>`, the name in any letter case |
| `c.header_lines()` | all of them, as sent |
| `c.cookie("session")` | `Option<str>` |
| `c.raw_param("id")`, `c.raw_query_value("q")` | undecoded bytes |
| `c.body()` | `[u8]`, with chunked coding removed |
| `c.json<State, T>()?` | the body as `T`, which is `@derive(std.Json)`, or as a `std.json.Value` |
| `c.document()?` | the body as an `akhal.Document` |

**The response**

| | |
|---|---|
| `c.text(200, s)`, `c.number(200, n)` | plain text |
| `c.send(200, value)` | JSON, of a type that is `@derive(std.Json)` |
| `c.send_document(200, move doc)` | an `akhal.Document` as JSON |
| `c.bytes(200, "image/png", b)` | anything else, HTML included |
| `c.set("Name", "value")` | adds a header line |
| `c.set_status(201)`, `c.status()` | sets and reads the status alone |
| `c.close_after()` | closes the connection afterwards |

The last body set is the one sent, and a handler that sets none sends an empty 200. Akhal writes
`Date`, `Content-Length`, `Content-Type` and `Connection` itself and ignores `c.set` for them. It also
drops a header whose value has a line's end in it, so text from a client cannot add headers.

A redirect is a status and a header: `c.set("Location", "/login"); c.text(303, "")`.

**A value taken from `c` while `c` is being written to** is refused by the compiler. Bind it first:

```blood
let name: str = c.param("name") ?? "you"
c.text(200, "hello $name\n")
```

**A body that is not what it should be** is the handler's to answer:

```blood
let d: Draft = try { c.json<State, Draft>()? } catch {
    std.json.Bad { .. } => { c.text(400, "expected {\"text\": \"...\"}\n"); return },
}
```

## State

There is one worker process for each CPU, and **each has its own copy of the state**. A counter in
`c.state` counts one worker's requests, and a list kept there is another list in the next worker. Put
configuration, keys and caches in the state, and what requests share in a database.

## Middleware

Middleware is a handler that calls `c.next()`, which runs what comes after it. One that does not call
it answers the request on the spot. `app.wrap(f)` puts it around the routes registered **after** it.

```blood
fn signed_in_only(mut c: akhal.Ctx<State>) {
    let who: str = user_of(c.state.secret, c.cookie("session") ?? "") ?? ""
    if who.is_empty() { c.text(401, "sign in first\n"); return }
    c.keep(who)
    c.next()
}
```

`c.keep(text)` leaves one text for the handlers after it, which read it with `c.kept()`. Middleware may
wait too, for a task that looks a session up in a database, say; the handler that goes on then calls
`c.next()`.

It runs around every kind of route: before a file is sent, before a WebSocket upgrade is taken, and
around a gRPC method. Middleware on the outermost `Routes` also runs for requests no route matches.

`akhal.compress` is middleware that sends text and JSON as gzip to clients that take it.

## Waiting

A handler that has to wait says for what, names the handler that goes on, and returns. The worker
serves others meanwhile.

| | |
|---|---|
| `c.after(ms, then)` | time |
| `c.fetch(akhal.Fetch { url }, then)` | the answer of another server |
| `c.task(name, input, then)` | work that blocks, done in a helper process |
| `c.again(ms)` | the same handler once more |

Make it the last thing the handler does. `then` finds the same request, parameters and body, and what
was given to `c.keep`. Status and headers set before the wait are kept, a body is not. Code after
`c.next()` in middleware runs before the wait. The middleware does not run
again.

A handler cannot name itself, or two each other, as `then`. `c.again(ms)` runs the same one once more,
and `c.current()` is the handler that runs now, to give to `task` or `fetch`. One that takes several
turns says with `c.keep` which is next; [the example below](#a-stream-that-asks-a-database) does.

### Other servers

```blood
fn weather(mut c: akhal.Ctx<State>) {
    c.fetch(akhal.Fetch { url: "https://api.example.com/now", headers: [("Accept", "application/json")], timeout_ms: 5000 }, got_weather)
}

fn got_weather(mut c: akhal.Ctx<State>) {
    if c.reply_status() != 200 { c.text(502, "no weather today\n"); return }
    let body: Vec<u8> = c.reply_body().to_vec()
    c.bytes(200, "application/json", body)
}
```

`Fetch` has `url`, `method` (`.Get`), `headers`, `body`, `timeout_ms` (10,000) for all of it, and
`max_reply` (8 MiB). The answer is in `c.reply_status()`, `c.reply_header(name)`, `c.reply_body()` and
`c.reply_json<State, T>()?`. A 404 or a 500 is an answer; when none came the status is 0 and
`c.reply_error()` says why. The certificate of an `https` server is checked, connections are used
again, and redirects are not followed.

Never fetch a URL a client chose without checking it against a list: it can point into your own network.

### Tasks: databases, files, slow hashes

What blocks runs in helper processes. An application says what its tasks do in a layer of
`akhal.Tasks`, starts with `serve_with_tasks`, and says how many helpers there are:

```blood
layer Store(path: str): akhal.Tasks needs { std.sys.Fs } {
    fn run(name: str, input: [u8]) -> Vec<u8> fails { akhal.TaskFailed } {
        if name == "read" {
            return try { std.sys.Fs.read(path)? } catch {
                std.sys.IoError { .. } => fail akhal.TaskFailed { why: "cannot read it" },
            }
        }
        fail akhal.TaskFailed { why: "no task $name" }
    }
}

fn page(mut c: akhal.Ctx<State>) { c.task("read", "", got_page) }
fn got_page(mut c: akhal.Ctx<State>) {
    if c.reply_status() != 200 { c.text(500, "sorry\n"); return }
    let body: Vec<u8> = c.reply_body().to_vec()
    c.bytes(200, "text/html; charset=utf-8", body)
}

pub fn main() -> u8 {
    provide { std.sys.Host } {
        provide { akhal.Native, Store("page.html") } {
            try { akhal.serve_with_tasks(State {}, app(), akhal.Options { helpers: 4 })?; 0 } catch {
                e => { std.sys.Stdio.eprintln("$e"); 1 },
            }
        }
    }
}
```

Input and output are bytes; `std.json.encode` and `c.reply_json` carry values. `reply_status` is 200
when the task did its work, 500 when it failed, with its `why` in `c.reply_error()`, and 0 when no answer came within 30 seconds or there
are no helpers. A helper does one task at a time, so `helpers` is how many can block at once. One that
traps fails its task and is started again. To log from a task, let the layer have
`needs { std.sys.Stdio }` and call `std.sys.Stdio.eprintln`.

The helpers are forked from the process that called `serve_with_tasks`: open a database in the task,
not before. [`examples/notes`](../examples/notes/main.blood) is a JSON API over SQLite made this way.
It has one helper: SQLite has one writer, and Blood 0.0.26's `bsqlite` answers a second with `Busy` at
once, whatever `set_busy_timeout` says. With more helpers, a task has to try again when it gets `Busy`.

### Time and random bytes

`c.now()` is the time in seconds since 1970, and `c.random(n)` gives bytes fit for keys and session
names, as a `Vec<u8>`: `std.enc.hex_str(c.random(16))`.

## Streaming

`c.stream(status, kind)` begins a body that is sent piece by piece, `c.write(bytes)` adds to it, and
what a handler has written goes out when it returns. A handler that ends in a wait goes on with the
body in the next one, and the first that does not ends it. `c.streaming()` says whether it has begun.

```blood
fn story(mut c: akhal.Ctx<State>) {
    if !c.streaming() { c.stream(200, "text/plain; charset=utf-8"); c.keep("0") }
    let i: i64 = akhal.parse_i64(c.kept()) ?? 0
    if i >= 10 { c.write("the end.\n"); return }
    c.write("word $i, ")
    c.keep("${i + 1}")
    c.again(50)
}
```

For server-sent events, stream `text/event-stream` and write with `c.event(name, data)`; the name may be
empty. A wait is not over before the client has taken what was sent, so a slow client holds up its own
stream and nothing piles up. The body is not compressed.

### A stream that asks a database

The first task is asked for before the stream begins, so that a 404 is still possible. `shown` then runs
by turns after a task and after a second's wait, and `keep` says which it was:

```blood
fn live(mut c: akhal.Ctx<State>) { c.keep("asked"); c.task("count", c.param("id") ?? "", shown) }

fn shown(mut c: akhal.Ctx<State>) {
    if c.kept() == "waited" {
        c.keep("asked")
        c.task("count", c.param("id") ?? "", c.current())
        return
    }
    if c.reply_status() != 200 { if !c.streaming() { c.text(404, "no such thing\n") }; return }
    if !c.streaming() { c.set("Cache-Control", "no-store"); c.stream(200, "text/event-stream") }
    c.event("count", std.text.from_utf8_lossy(c.reply_body()))
    c.keep("waited")
    c.again(1000)
}
```

## Forms and uploads

`akhal.form_fields(c.body(), max)?` reads an `application/x-www-form-urlencoded` body into fields with a
`name` and a `value`. A `multipart/form-data` body is read with `multipart_parts`:

```blood
let kind: str = c.header("content-type") ?? ""
let parts: Vec<akhal.Part> = try { akhal.multipart_parts(c.body(), akhal.multipart_boundary(kind), 10)? } catch {
    _ => { c.text(400, "expected a form\n"); return },
}
for p in parts { if p.name == "file" { let bytes: [u8] = c.body()[p.from..p.to]; c.number(200, bytes.len.to_i64()) } }
```

A part has a `name`, the `file` name the client gave, or the empty string, and its `kind`. The file name is the client's text: never
use it as a path. All of an upload is in memory while it arrives, and `Options.max_body`, 1 MiB unless
you say otherwise, is the most it may be. [`examples/upload`](../examples/upload/main.blood) keeps
uploads on disk and serves them back.

## Cookies and sessions

`c.cookie(name)` reads one, and a header sets one:
`c.set("Set-Cookie", "session=$s; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=28800")`.
[`examples/login`](../examples/login/main.blood) signs a user in with a password hashed by scrypt and
keeps the session in a signed cookie that every worker can check.

## Static files

`app.files("/static", "/var/www")` answers from a directory, with the type the file's name says and the
`.br` or `.gz` beside it where the client takes one. A worker keeps what it has read, up to 64 MiB, and
asks the kernel before each answer whether the open file has changed, so replacing a file changes the
next one. A directory or symbolic link that is exchanged, and a `.br` or `.gz` that is new, are seen
within a second. A path may
hold letters, digits, `.`, `-`, `_` and `/` alone, and no segment of it may be `.` or `..`. There is no
index file and no listing, and byte ranges are not served.

## WebSocket

```blood
app.ws("/ws", echo)
fn echo(mut c: akhal.Ctx<State>) { c.send_message(true, c.message()) }
```

Akhal answers the upgrade, pings and the close, and runs the handler once for each message.
`c.message()` is the payload, `c.message_is_text()` tells text from binary, and `c.send_message(text,
bytes)` sends one, as often as you like; `c.echo_message()` sends the message back as it came. The
middleware around the route runs for the upgrade and not for the messages. `c.kept()` belongs to the
connection: what middleware kept is there for each message, and what the handler keeps for the next.

Browsers let any site open a WebSocket to yours with your user's cookies: check
`c.header("origin")` in that middleware. A message's handler may not wait, and it reaches no
connection but its own. A request that is no upgrade gets 426. WebSocket runs over HTTP/1.1 only.

## gRPC

`app.rpc("/package.Service/Method", handler)` answers a unary call over HTTP/2. The handler reads the
message by field number and writes its answer the same way:

```blood
fn get_sum(mut c: akhal.Ctx<State>) {
    c.put_i64(1, (c.field_i64(1) ?? 0) + (c.field_i64(2) ?? 0))
}
```

`c.field_i64`, `c.field_str` and `c.field_bytes` give an `Option`; `c.put_i64` and `c.put_bytes` write
a field, strings with the latter. The call's status is always 0, and streaming calls are not supported.

## HTTPS and HTTP/2

```blood
akhal.Options {
    port: 80, tls_port: 443, cert: "/etc/ssl/site.pem", key: "/etc/ssl/site.key",
    listen: [akhal.Listen { port: 8443, tls: true, h2: true }, akhal.Listen { port: 8082 }],
}
```

OpenSSL does the TLS. A port in `listen` with `h2` offers HTTP/2 in the handshake; one with a `cert` and
`key` of its own reads them again when they change, so a renewed certificate needs no restart. HTTP/2
without TLS works on every cleartext port, for clients that begin with it. Handlers are the same
whichever version carried the request.

## HTTP/3

HTTP/3 is a package of its own, `akhal_h3`, because it needs libraries that not every system has:
ngtcp2 1.16 with its OpenSSL part, nghttp3 1.12 and OpenSSL 3.5, or newer ones. On Ubuntu 26.04 they are
`libngtcp2-dev libngtcp2-crypto-ossl-dev libnghttp3-dev libssl-dev`; Ubuntu 24.04 does not have them.

`package.blood` gets it from the same commit as Akhal, beside the entry for `akhal`:

```blood
Dep {
    name: "akhal_h3"
    source: .Git { url: "https://github.com/atomsprout/akhal.git", tag: "v0.2.0", path: "h3" }
    allow_ffi: true
}
```

and `main` turns it on:

```blood
fn moved(mut c: akhal.Ctx<State>) { c.set("Alt-Svc", "h3=\":443\"; ma=86400"); c.next() }

pub fn main() -> u8 {
    let app: akhal.Routes<State> = akhal.routes()
    app.wrap(moved)    // before the routes it is for
    app.get("/", home)
    provide { std.sys.Host, akhal.Native, akhal_h3.Native } {
        akhal_h3.enable()
        let o: akhal.Options = akhal.Options {
            port: 80, tls_port: 443, h3_port: 443, cert: "/etc/ssl/site.pem", key: "/etc/ssl/site.key",
        }
        try { akhal.serve(State {}, app, o)?; 0 } catch { e => { std.sys.Stdio.eprintln("$e"); 1 } }
    }
}
```

The handlers are the same. A browser begins over TCP and changes to HTTP/3 when an answer has that
`Alt-Svc` header; UDP has to reach the port too. Waits, streams, files, compression and tasks work as over
the other versions. WebSockets and gRPC do not come over HTTP/3, and neither do 0-RTT and connections that
move to another address. A handler gets a request when all of it has arrived.

## JSON of any shape

`std.json.Value` holds JSON without a type to bind it to: `c.json<State, std.json.Value>()?`, and
`c.send(200, value)`. `akhal.Document` does as well, in memory that serves the next request, and costs
about 30% less CPU for a document of 13 KB. Its values are numbers that start at 0, the root:

```blood
let doc: akhal.Document = try { c.document()? } catch {
    std.json.Bad { .. } => { c.text(400, "not JSON"); return },
}
if doc.get(0, "count") is .Some(x) { doc.set_i64(x, (doc.as_i64(x) ?? 0) + 1) }
c.send_document(200, move doc)
```

`doc.kind(x)` says what a value is, `doc.len(x)` how many members it has, `doc.at(x, i)` and
`doc.key(x, i)` reach the `i`th of them, and `doc.get(x, "k")` an object's member by name. `as_i64`,
`as_f64`, `as_bool` and `as_str` read a value; `set_i64`, `set_f64`, `set_bool`, `set_str` and `set_null`
replace one; `swap(x, i, j)` and `reverse(x, from, to)` reorder an array. It does not add or remove
values yet. `Document.new()` and `doc.parse(bytes)?` make one outside a handler, and `doc.to_json()` and
`doc.write(mut out)` write it.

## Bodies from strangers

- A body over `Options.max_body` is answered with 413 and never reaches a handler.
- `Options.inflate_body` lets a `gzip` or `deflate` body inflate to that many bytes. The default, 0,
  leaves it as it came.
- `akhal.json_shape_ok(body, max_depth, max_digits)` says whether JSON is worth parsing.
- `akhal.form_fields`, `multipart_parts` and `multipart_count` stop at the limit they are given.

## Tests

They need no socket. `akhal.build(state, routes)?` gives a `Ctx`, and `c.exchange` takes a raw request
and returns the raw response:

```blood
test "ada is greeted" {
    provide { akhal.Native } {
        let c: akhal.Ctx<State> = akhal.build(State { visits: 0 }, app())?
        assert c.exchange("GET /hello/ada HTTP/1.1\r\nHost: a\r\n\r\n").ends_with("hello ada\n")
    }
}
```

Waits take no time there. `c.stub_reply(200, body)`, before `exchange`, is what the next `fetch` or
`task` is answered with, and `c.stub_reply(0, "timed out")` is none. For several, call it several times.
A wait for which none is left fails, with status 0.

## Signatures

What the tables above leave out, for `c: Ctx<S>`:

```blood
fn after(ms: u64, then: fn(mut Ctx<S>))
fn again(ms: u64)
fn current() -> fn(mut Ctx<S>)
fn fetch(move f: Fetch, then: fn(mut Ctx<S>))
fn task(name: str, input: [u8], then: fn(mut Ctx<S>))
fn reply_status() -> u16
fn reply_error() -> str
fn reply_header(name: str) -> Option<str>
fn reply_body() -> [u8]
fn reply_json<S, T: std.Json>() -> T fails { std.json.Bad }
fn keep(text: str)
fn kept() -> str
fn now() -> i64
fn random(n: u64) -> Vec<u8>
fn stream(status: u16, kind: str)
fn streaming() -> bool
fn write(piece: [u8])
fn event(event: str, data: str)
fn message() -> [u8]
fn send_message(text: bool, payload: [u8])
fn stub_reply(status: u16, body: str)
```

`blood map 'akhal.*' --sig` lists everything, with the version you have.

## Options

`akhal.serve(state, app)?` takes the defaults, and `akhal.serve(state, app, akhal.Options { port: 3000 })?`
some of your own.

| | default | |
|---|---|---|
| `host`, `port` | `"0.0.0.0"`, 8080 | |
| `workers` | 0 | one for each CPU |
| `helpers` | 0 | processes that run tasks |
| `tls_port`, `cert`, `key` | off | HTTPS |
| `listen` | `[]` | more ports |
| `h3_port` | off | HTTP/3 over UDP, with `akhal_h3` and the same `cert` and `key` |
| `max_body` | 1 MiB | the largest request body |
| `inflate_body` | 0 | what a compressed one may inflate to |
| `idle_ms`, `request_ms` | 75,000, 30,000 | how long a connection may idle, and a request take to arrive |
| `backlog` | 4096 | |
| `max_held` | 384 MiB | a worker that holds more closes the connections holding the most |
| `engine` | `.Auto` | io_uring where there is one, or `.Epoll` |

`serve` returns only when it cannot start, with an `akhal.ServeError`. SIGTERM ends it. `build` and
`serve` refuse two routes that match the same requests. A path takes up to 16 parameters, and JSON up
to 512 levels.
