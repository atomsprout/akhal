# Submitting the entry to HttpArena

The entry is proposed in <https://github.com/http-arena/HttpArena/pull/2230>, from the branch `add-akhal`
of a fork. It is `frameworks/akhal/` there, and a copy of this directory without `test.py` and this file.

## Changing it

1. Commit and push the change to Akhal.
2. Put that commit's hash in `image/package.blood`, twice, and write `image/package.lock` anew: delete the
   old one first, because `blood pkg lock` keeps a pin it finds.
3. Copy the directory into a clone of HttpArena and check it as the board does:

   ```bash
   ./scripts/validate.sh akhal
   ./scripts/spec.sh akhal
   ```

4. Commit here and on the branch, push both, and comment `/review` on the pull request, then
   `/benchmark -f akhal`. `/submit` asks for the merge.

## What it measured (2026-12-30)

| Check | Result |
|---|---|
| `validate.sh`, on arm64 | 164 passed, 0 failed; the testssl.sh scan needs a tool that was missing |
| Http11Probe | 170 of 170 |
| h2spec 2.6.0 | 144 of 145 |
| autobahn-testsuite 25.10.1 | 244 of 244 |
| h3spec 0.1.15, run by itself | 76 of 81 |
| `resilience.sh`, before HTTP/3 was added | 39 of 43, nothing killed for memory and nothing crashed |

The board's own numbers are in [the roadmap](../docs/ROADMAP.md).

## What is known and not fixed

- **One h2spec check**, `http2/3.5/2`, an invalid connection preface: Akhal answers it with an HTTP/1.1
  status, because the port it arrives on serves HTTP/1.1 as well.
- **Five h3spec checks**, about server push and malformed frames on the control stream, which nghttp3
  reads and Akhal never sees.
- **Eight resilience attacks are `degraded`** on a 4-CPU VM: while about twenty thousand connections are
  held, the harness's liveness request often does not get in. Memory stays flat, and the server answers
  again when the attack stops.

After a merge, the README's badge is in <https://http-arena.com/badge/index.json> under `akhal`.
