# Akhal

An Express-style HTTP framework for [Blood](https://github.com/anomalyco/blood), built for speed.

```blood
fn server_name(mut c: akhal.Ctx<State>) {
    c.next()
    c.set("Server", "akhal")
}

fn hello(mut c: akhal.Ctx<State>) {
    let name: str = c.param("name") ?? "you"
    c.text(200, "hello $name\n")
}

pub fn main() -> u8 {
    let app: akhal.Routes<State> = akhal.routes()
    app.wrap(server_name)
    app.get("/hello/{name}", hello)
    provide { std.sys.Host, akhal.Native } {
        try { akhal.serve(State {}, app)?; 0 } catch { e => { std.sys.Stdio.eprintln("$e"); 1 } }
    }
}
```

This is a prototype. Blood itself is pre-alpha, so do not put it in production.

## What it does

- Routes with `{name}` parameters and a last `*rest`, groups with `mount`, 404 and 405 with `Allow`.
- Middleware is a handler that calls `c.next()`. It covers the routes registered after it.
- Query, headers, JSON in and out, bodies with a length or in chunks, pipelining, `Expect`.
- HTTPS through OpenSSL.
- One process per CPU. A handler that traps ends its own worker, which drops that worker's
  connections, and the supervisor starts a new one. Workers do not share `state`.

Not there yet: HTTP/2, WebSocket, compression, streaming, static files, handlers that wait
without blocking their worker, anything but Linux.

## Build and test

Needs Blood 0.0.26, clang and the OpenSSL headers.

```sh
blood test
blood run hello.main
blood build live.main -o live && python3 tests/server_test.py ./live
```

## Speed

Median of 4 rounds of 2 seconds, one CPU for the server, three for wrk, 256 connections, on a
4-CPU cloud VM (2026-12-29):

| requests/s | Akhal | ntex 4.13 | Gin 1.13 |
|---|---:|---:|---:|
| `GET`, router and one middleware | 150,704 | 126,339 | 39,843 |
| `GET`, `POST` and chunked `POST` | 137,452 | 134,339 | 40,042 |
| JSON, 20 items | 116,477 | 94,939 | 20,373 |

Rounds differ by 10% and sometimes far more on this machine, so the second row is a tie. The
numbers do not compare with those of HttpArena, which uses 64 cores.

Everything Akhal does in user space for a small `GET` takes about 105 ns, with 1 route or 500 and
with 0 middleware or 10 (`bench/layers`). A request over a socket takes about 6,800 ns, nearly
all of it in the kernel.

To repeat it, build `bench.main` with `--opt 3 --lto full`, build `bench/ntex` and `bench/gin`,
and pass the binaries to `bench/run.sh ROUNDS SECONDS name=path ...`.
