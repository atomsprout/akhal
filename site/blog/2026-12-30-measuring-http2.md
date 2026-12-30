---
slug: measuring-http2
title: What HTTP/2 costs, measured next to ntex
authors: [akhal]
tags: [benchmarks, http2]
---

Akhal answers HTTP/1.1, HTTP/2, WebSocket and gRPC from one `serve`, and until this
week only the HTTP/1.1 side had numbers behind it. Here is what the HTTP/2 side
measures, against [ntex](https://github.com/ntex-rs/ntex), the fastest HTTP/2 entry on
HttpArena's flagship board.

<!-- truncate -->

## How the runs were made

Both servers answered the same request — the baseline `GET /baseline11?a=13&b=42` — over
256 connections carrying 100 streams each, pinned to one CPU, in three-second windows run
one after another and interleaved, so that a noisy minute hits both. The client is
`h2load`. The number below is the mean latency of a request.

| Profile | Akhal | ntex |
|---|---|---|
| baseline over HTTP/2, TLS | **1.21 µs** | 1.54 µs |
| baseline over cleartext HTTP/2 | **1.08 µs** | — |
| JSON over cleartext HTTP/2 | 5.26 µs | — |
| gRPC unary | 1.81 µs | — |

The HTTP/2 path shares everything below the frame layer with the HTTP/1.1 one: the same
io_uring submission loop, the same buffers, the same handler chain. What the frames add
is the HPACK table and the per-stream window, and the measurement says that costs about
a sixth of a microsecond over cleartext.

## What is not in the number

A benchmark window is not a conformance suite. Alongside these runs Akhal now passes
169 of 170 checks in Http11Probe and 140 of 145 in h2spec, and that is the part worth
keeping an eye on: a frame the specification refuses must be refused the way it names,
whatever it costs. Several of the fixes those suites asked for — stream states, window
overflow, trailers — landed in the same week as the numbers above.
