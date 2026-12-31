---
slug: sixty-four-cores
title: What 64 cores showed that 4 did not
authors: [akhal]
tags: [benchmarks, http2, http3]
---

HttpArena ran Akhal's entry on its own machine for the first time. It came first of 172 on the plain
baseline, and 64th of 71 on static files over HTTP/2. Both numbers were news to us, and the second was
the useful one.

<!-- truncate -->

## Thirty times too slow

Akhal kept the contents of static files in memory and asked the disk before every answer whether the file
had changed, with a `stat` of its path. On one CPU that looked harmless: 4.2 µs of kernel time for an
answer. On six it was 12.1 µs for the same answer, because a path is looked up through directory entries
that every process shares, and each look writes to their counters. At 64 processes there was little
time for anything else: 45,601 requests a second, where the leaders pass a million.

A worker now keeps the file open and asks about the descriptor, which only it uses. Requests that arrive
together share one look. The path itself is looked up again once a second, which is how a symbolic link
that now points elsewhere is noticed.

| Static files over HTTP/2, CPU per answer | Before | After |
|---|---:|---:|
| 1 worker | 9.4 µs | 5.2 µs |
| 6 workers | 18.6 µs | 6.9 µs |

These are from our 12-CPU test container. *Added after the second run on the 64-core machine, the same
day:* 768,813 requests a second there, from 45,601, and 20th of 71. The leaders do twice that.

## 59 bytes where 23 do

The same run showed 59 bytes for each small HTTP/2 answer, against 23 for the leaders. Akhal wrote every
header field out in full, every time. HPACK lets a server put a field in a table the client keeps, and
name it by a number from then on. Now a field that answers repeat costs one byte, and the small answer is
23 bytes too. It also takes less CPU: 0.33 µs, from 0.39.

Writing that turned up a bug in the other direction. The table of what a *client* had sent was kept as
text, and a header that is not UTF-8 changed size on the way in. Counted wrongly, the table could be
driven below zero, which ends a worker. If you serve HTTP/2 with an earlier commit, update.

## Also in 0.2.0

- **HTTP/3**, as an optional package over ngtcp2 and nghttp3.
- **Handlers that wait**: `c.fetch` for other servers, `c.task` for what blocks, streamed responses and
  server-sent events.
- **[A guide](/guide/guide)** to all of it, and [materials for coding agents](/guide/ai).

The places are from [the pull request](https://github.com/http-arena/HttpArena/pull/2230) that proposes
the entry; it is not merged, and the leaderboard does not show them.
