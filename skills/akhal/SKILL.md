---
name: akhal
description: Write web servers and APIs in Blood with the Akhal framework - routes, middleware, JSON, databases, sessions, uploads, server-sent events, WebSocket, gRPC, tests and deployment. Use when a project depends on akhal or the user asks for an HTTP server in Blood.
---

# Writing applications with Akhal

Akhal and Blood are too new for you to know them. Do not write from memory of Express, Go or Rust:
read <https://akhal.dev/llms-full.txt> first, which holds the guide and five whole applications, and copy
from the one that is closest. For the language, `blood guide language`, `blood guide std` and
`blood guide traps` are in the toolchain, `blood map 'akhal.*' --sig` lists what Akhal has, and
`blood map 'std.json.*' --sig` a part of the standard library.

## How to work

1. Copy `package.blood` from the README, with its grants. Run `blood pkg lock`.
2. Write a little and run `blood check`. Its messages name the fix; read the hint.
3. Test handlers with `akhal.build` and `c.exchange`, without a socket. Then run the server and `curl` it.
4. It runs on Linux only. On a Mac use a container, with `--security-opt seccomp=unconfined`.

## The shape of an application

```blood
namespace app

@derive(Copy)
struct State {}

@derive(std.Json)
struct Draft { text: str }

fn create(mut c: akhal.Ctx<State>) {
    let d: Draft = try { c.json<State, Draft>()? } catch {
        std.json.Bad { .. } => { c.text(400, "expected {\"text\": \"...\"}\n"); return },
    }
    c.task("create", std.json.encode(d), created)
}

fn created(mut c: akhal.Ctx<State>) {
    if c.reply_status() != 200 { c.text(503, "try again later\n"); return }
    let body: Vec<u8> = c.reply_body().to_vec()
    c.bytes(201, "application/json", body)
}

layer Work: akhal.Tasks {
    fn run(name: str, input: [u8]) -> Vec<u8> fails { akhal.TaskFailed } {
        if name == "create" { return input.to_vec() }
        fail akhal.TaskFailed { why: "no task $name" }
    }
}

fn app() -> akhal.Routes<State> {
    let app: akhal.Routes<State> = akhal.routes()
    app.post("/things", create)
    app
}

pub fn main() -> u8 {
    provide { std.sys.Host, akhal.Native, Work } {
        try { akhal.serve_with_tasks(State {}, app(), akhal.Options { helpers: 2 })?; 0 } catch {
            e => { std.sys.Stdio.eprintln("app: $e"); 1 },
        }
    }
}

test "a thing is created" {
    provide { akhal.Native } {
        let c: akhal.Ctx<State> = akhal.build(State {}, app())?
        c.stub_reply(200, "{\"text\":\"hay\"}")
        let got: str = c.exchange("POST /things HTTP/1.1\r\nHost: a\r\nContent-Length: 14\r\n\r\n{\"text\":\"hay\"}")
        assert got.starts_with("HTTP/1.1 201 ")
    }
}
```

Without tasks, `akhal.serve(State {}, app())` and no `Work`.

## What goes wrong most

- **A handler cannot read a file, query a database or call a server.** It has no `needs`. It asks with
  `c.task` or `c.fetch` and answers in the function it names.
- **State is one copy for each CPU.** A `Vec` in `c.state` looks shared in a test and is not. Shared data
  goes in a database, through a task.
- **A continuation cannot be the function that names it.** Use `c.again(ms)`, or `c.current()`.
- **`c.text(200, "hi ${c.param("id") ?? ""}")` does not compile**: `c` is read while it is written to.
  Bind the value with `let` first.
- `c.json` takes both type arguments: `c.json<State, Draft>()`.
- Middleware wraps only the routes registered after it.
- `let` bindings can be changed; there is no `var`. A `mut` parameter is passed as `f(mut x)`, and a
  method call on it needs nothing.
- `str` has `upper`, `lower`, `trim`, `split`, `contains`, `starts_with`, `find`; views of a local string
  that outlive it need `.clone()`. A slice of bytes becomes a `Vec<u8>` with `to_vec()`, and
  `std.bytes.of_str(s)` makes one from a text.
- `provide` is for `main` and tests. Everything between a layer and `main` says what it `needs`.
- A `Content-Length` in a test has to be the length of the body, or `exchange` returns nothing.
