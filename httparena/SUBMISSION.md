# Submitting the entry to HttpArena

Everything the pull request needs, as it stands on 2026-12-30. The commit of Akhal it is built from
is the one `image/package.blood` and `image/package.lock` pin.

## What is submitted

One directory, `frameworks/akhal/`, in [http-arena/httparena](https://github.com/http-arena/httparena):

| File | What it is |
|---|---|
| `meta.json` | the entry: its name, language, type, the profiles it takes, the opt-in suites |
| `Dockerfile` | two stages: Blood 0.0.26 builds `arena`, Ubuntu 24.04 runs it under mimalloc |
| `image/package.blood`, `image/package.lock` | Akhal from its repository, pinned to one commit |
| `src/main.blood` | the handlers, the routes and the listeners |
| `README.md` | the profile table and what each route answers |

The repository's `httparena/test.py` is **not** part of the entry: it is how this repository checks
the entry before the copy, and the upstream repository has no place for it.

## The one thing still open

Whether `akhal.Document` may answer the `json` profile, since a JSON library by the framework's own
authors has to be established beyond the framework. It is asked in
<https://github.com/http-arena/HttpArena/discussions/2228>. If the answer is no, `POST /json` takes
a `std.json.Value` instead.

## The steps

1. Fork <https://github.com/http-arena/httparena> on GitHub.
2. Clone the fork and copy the entry into it:

```bash
git clone https://github.com/<you>/httparena.git
cd httparena
mkdir -p frameworks/akhal
cp -r /path/to/akhal/httparena/. frameworks/akhal/
rm -f frameworks/akhal/test.py frameworks/akhal/SUBMISSION.md
```

3. Check it the way the board does, from the clone. It wants Docker and the network: the image
   downloads Blood 0.0.26 and clones Akhal at the pinned commit, which takes a few minutes the
   first time. These steps were run here exactly as they are written, from a fresh copy: the
   image built and validation came back 162 passed, 0 failed.

```bash
./scripts/validate.sh akhal
```

4. Commit on a branch of its own and open the pull request against `main`:

```bash
git switch -c add-akhal
git add frameworks/akhal
git commit -m "Add Akhal, an Express-style HTTP framework for Blood"
git push -u origin add-akhal
```

The board's own instructions for a new framework are at <https://http-arena.com/docs/add-framework/>.

## What the entry claims

```json
"type": "experimental", "mode": "tuned", "enabled": true
```

- **experimental** because Akhal has no production use to point to.
- **tuned** because Blood is a pre-release and Akhal is pinned to a commit, not a release. The
  settings that are not Akhal's defaults are in the entry's `README.md`.

Twenty profiles, every one of them scored except `static-tls`, which the board keeps as a reference:

```
baseline limited-conn async connections-1m latency-1m latency-10k json json-comp json-tls 8gbit
echo-ws echo-ws-pipeline echo-ws-limited baseline-h2 baseline-h2c json-h2c static-tls static-h2
unary-grpc unary-grpc-tls
```

Three opt-in suites: `"spec": ["h1", "h2", "ws"]`, `"tls_check": true`, `"resilience": true`.

## What it measured here

Run locally on a 4-CPU VM, one CPU for the server, with the image built from the pinned commit:

| Check | Command | Result |
|---|---|---|
| Validation | `./scripts/validate.sh akhal` | 162 passed, 0 failed |
| HTTP/1.1 conformance | `./scripts/spec.sh akhal` | Http11Probe 170 of 170 |
| HTTP/2 conformance | the same run | h2spec 2.6.0 144 of 145 |
| WebSocket conformance | the same run | autobahn-testsuite 25.10.1 244 of 244 |
| TLS | part of validation, `tls_check` | pass, certificate replaced under the server without a restart |
| Resilience | `./scripts/resilience.sh akhal` | 39 of 43, nothing killed for memory and nothing crashed |

## What is known and not fixed

Three things, none of them a reason to hold the entry back:

1. **One h2spec check**, `http2/3.5/2`, an invalid connection preface: Akhal answers it with an
   HTTP/1.1 status, because the port it arrives on serves HTTP/1.1 as well as cleartext HTTP/2. A
   server that spoke only HTTP/2 there would close instead. 144 of 145 is where that leaves it.
2. **Eight resilience attacks are `degraded`**, not `survived`: keepalive-hoard, qvalue-cpu-bomb,
   cookie-flood, percent-decode-quadratic, range-bomb, madeyoureset, ws-giant-frame and
   tls-handshake-flood. Each holds about twenty thousand connections, and while it does, the
   liveness request the harness sends every second often does not get in. Memory stays flat and the
   server answers again the moment the attack stops. On the published results, almost every entry
   `survived` these same eight on the board's own machine, and the harness's own notes say the
   liveness probe competes with the attack for ephemeral ports -- here the attacker's client failed
   12,773 of its own connects in the same run. Read this VM's eight with that in mind; the board
   measures the entry itself.

All forty-three attacks now reach a route of the entry's: the six that used to report
`no-endpoint` -- decompression-bomb, decomp-codec-bypass, hashdos, json-nesting-bomb,
multipart-flood and json-bignum -- dial `POST /parse`, which this entry answers, and all six
survived. That is what took the score from 33 of 37 to 39 of 43, the same denominator the entries
at the top of that board are measured on.

What was found and fixed while preparing this, all of it in Akhal itself:

- `POST /parse` and what a server needs to answer it safely: a `gzip` or `deflate` request body
  inflated into room the server chose, a form parser capped at its field count, a multipart counter
  capped at its parts, and a check that turns away JSON nested too deep or holding a number no one
  meant to write. A body past `max_body` is read and dropped so its sender hears 413 on a
  connection that is still there.

- A WebSocket message of several frames belonged to the worker, not to the connection, so a client
  that stopped in the middle left its state on the next connection that worker read. Autobahn went
  from 150 of 244 to 244 of 244.
- Stream states, window overflow, trailers and a dozen other things h2spec reads strictly: 114 of
  145 to 144 of 145.
- Absolute-form request targets, which RFC 9112 asks a server to accept: 169 of 170 to 170 of 170.
- Four attacks that ended in the container being killed for memory -- slow-read, window-stall,
  ws-fragment-bomb and ws-deflate-bomb -- now survive. A worker counts what is held for each
  client, the bytes the kernel still has for it included, and closes the connections holding the
  most once that passes what it may hold.

## After the pull request

The board runs its own measurements; the numbers in Akhal's `docs/ROADMAP.md` are from this VM and
are not what the leaderboard will publish. Once the entry has a result, the badge for the README is
in <https://http-arena.com/badge/index.json> under `akhal`, as `scopes.<family>.default.markdown`:

```md
[![HTTP Arena](https://img.shields.io/endpoint?url=https://http-arena.com/badge/akhal/h1.json)](https://http-arena.com/#type=experimental)
```
