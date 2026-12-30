"""Tests the entry against the contracts in HttpArena's documentation.

python3 httparena/test.py /path/to/arena     (ports 8080 and 8081 must be free)

These are Akhal's own tests. They do not replace HttpArena's validation of a submitted entry.
"""
import base64, gzip, hashlib, http.client, json, os, random, signal, socket, ssl, subprocess, sys, tempfile, threading, time, unittest

BIN = os.path.abspath(sys.argv.pop(1))
RND = random.Random(int(os.environ.get("SEED", time.time_ns())))
PRODUCTS = [{"id": i, "name": f"Thing {i} \"é\"", "category": RND.choice(["tools", "books"]), "price": RND.randint(1, 999),
             "quantity": RND.randint(1, 99), "active": i % 2 == 0, "tags": ["new", "fast"][: i % 3],
             "rating": {"score": i % 50, "count": i * 3}} for i in range(1, 51)]


def setUpModule():
    global proc, tmp
    tmp = tempfile.TemporaryDirectory()
    t = tmp.name
    with open(t + "/d.json", "w") as f:
        json.dump(PRODUCTS, f)
    # A few static files, as the static profiles are served from a directory on disk.
    os.mkdir(t + "/static")
    with open(t + "/static/reset.css", "w") as f:
        f.write("*{box-sizing:border-box}\n" * 40)
    with open(t + "/static/app.js", "w") as f:
        f.write("export const go = () => 1\n" * 40)
    with open(t + "/static/manifest.json", "w") as f:
        json.dump({"name": "akhal"}, f)
    with gzip.open(t + "/static/reset.css.gz", "wb") as f:
        f.write(open(t + "/static/reset.css", "rb").read())
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=localhost", "-days", "2",
                    "-out", t + "/c.pem", "-keyout", t + "/k.pem"], check=True, capture_output=True)
    # The TLS section's own pair, which that listener reads again at every handshake.
    os.mkdir(t + "/certs-tls")
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=rotate",
                    "-days", "2", "-out", t + "/certs-tls/c.pem", "-keyout", t + "/certs-tls/k.pem"],
                   check=True, capture_output=True)
    proc = subprocess.Popen([BIN], env={**os.environ, "DATASET": t + "/d.json", "TLS_CERT": t + "/c.pem", "TLS_KEY": t + "/k.pem",
                                            "STATIC": t + "/static",
                                            "TLS_ROTATE_CERT": t + "/certs-tls/c.pem",
                                            "TLS_ROTATE_KEY": t + "/certs-tls/k.pem"})
    global certs_tls
    certs_tls = t + "/certs-tls"
    time.sleep(0.6)


def tearDownModule():
    proc.send_signal(signal.SIGTERM)
    proc.wait(5)
    tmp.cleanup()


def ask(method, path, body=None, headers={}, tls=False, conn=None):
    c = conn or (http.client.HTTPSConnection("localhost", 8081, timeout=10, context=ssl._create_unverified_context()) if tls
                 else http.client.HTTPConnection("localhost", 8080, timeout=10))
    if isinstance(body, str):
        body = body.encode()
    c.request(method, path, body, headers, encode_chunked=headers.get("Transfer-Encoding") == "chunked")
    r = c.getresponse()
    data = r.read()
    if not conn:
        c.close()
    return r.status, r.headers, data


def reorder(v, k):
    if isinstance(v, dict):
        return {key: reorder(x, k) for key, x in v.items()}
    if isinstance(v, list):
        v = [reorder(x, k) for x in reversed(v)]
        r = k % len(v) if v else 0
        return v[len(v) - r:] + v[:len(v) - r]
    return v


def same(a, b):
    if type(a) is not type(b):
        return False
    if isinstance(a, dict):
        return a.keys() == b.keys() and all(same(a[k], b[k]) for k in a)
    if isinstance(a, list):
        return len(a) == len(b) and all(map(same, a, b))
    return a == b


def unique_keys(pairs):
    assert len({k for k, _ in pairs}) == len(pairs), "a key twice"
    return dict(pairs)


WORDS = ["", " ", "id", "Name", "name", "é", "日本", "😀", "a\"b\\c/\t\n", "\0\x01\x7f", "\u2028", "0", "$ref", "null", "x" * 300, "\\u0041"]


def value(depth):
    kind = RND.randrange(9 if depth else 6)
    if kind == 0: return RND.choice([None, True, False])
    if kind == 1: return RND.choice([0, 1, -1, 2**31, 2**32 + 1, 2**53 - 1, 1 - 2**53, RND.randrange(10**9)])
    if kind == 2: return RND.choice([0.1 + 0.2, 1.5e-7, -2.5e-3, RND.random() + 0.001, 1.7976931348623157e308 * 0.99])
    if kind < 6: return RND.choice(WORDS)
    if kind < 8: return [value(depth - 1) for _ in range(RND.randrange(9))]
    return {RND.choice(WORDS) + str(RND.randrange(50)): value(depth - 1) for _ in range(RND.randrange(9))}


class Entry(unittest.TestCase):
    def test_baseline(self):
        for _ in range(20):
            a, b, n = (RND.randint(-999, 999) for _ in range(3))
            path = f"/baseline11?a={a}&b={b}"
            s, h, d = ask("GET", path)
            self.assertEqual((s, d), (200, str(a + b).encode()))
            self.assertTrue(h["Content-Type"].startswith("text/plain"))
            self.assertEqual(ask("POST", path, str(n))[2], str(a + b + n).encode())
            self.assertEqual(ask("POST", path, iter([str(n).encode()]), {"Transfer-Encoding": "chunked"})[2], str(a + b + n).encode())

    def test_requests_split_at_every_byte(self):
        wires = [b"GET /baseline11?a=13&b=42 HTTP/1.1\r\nhost: a\r\nconnection: close\r\n\r\n",
                 b"POST /baseline11?a=13&b=42 HTTP/1.1\r\nHost: a\r\nConnection: close\r\ncontent-length: 2\r\n\r\n20",
                 b"POST /baseline11?a=13&b=42 HTTP/1.1\r\nHost: a\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n1\r\n2\r\n1\r\n0\r\n0\r\n\r\n"]
        open_ = []
        for wire, want in zip(wires, (b"55", b"75", b"75")):
            for cut in range(1, len(wire)):
                s = socket.create_connection(("localhost", 8080), timeout=5)
                s.sendall(wire[:cut])
                open_.append((s, wire[cut:], want))
        time.sleep(0.2)
        for s, rest, _ in open_:
            s.sendall(rest)
        for s, _, want in open_:
            reply = s.makefile("rb").read()
            s.close()
            self.assertTrue(reply.startswith(b"HTTP/1.1 200 ") and reply.endswith(b"\r\n\r\n" + want), reply)

    def test_delay(self):
        self.assertEqual(ask("GET", "/delay/0")[2], b"0")
        self.assertEqual(ask("GET", "/delay/x")[0], 400)
        bad = []
        def one(ms, tls):
            c = http.client.HTTPSConnection("localhost", 8081, context=ssl._create_unverified_context()) if tls else http.client.HTTPConnection("localhost", 8080)
            c.connect()
            t = time.monotonic()
            s, h, d = ask("GET", f"/delay/{ms}", conn=c)
            took = (time.monotonic() - t) * 1000
            if s != 200 or d != str(ms).encode() or not ms <= took < ms + 150 or not h["Content-Type"].startswith("text/plain"):
                bad.append((ms, s, d, took))
            c.close()
        ts = [threading.Thread(target=one, args=(RND.randint(1, 499), i % 4 == 0)) for i in range(64)]
        for t in ts: t.start()
        for t in ts: t.join()
        self.assertEqual(bad, [])

    def test_delay_pipelined_and_abandoned(self):
        wire = lambda ms: b"GET /delay/%d HTTP/1.1\r\nHost: a\r\n\r\n" % ms
        s = socket.create_connection(("localhost", 8080), timeout=5)
        s.sendall(wire(80) + wire(0) + wire(30) + b"POST /echo HTTP/1.1\r\nHost: a\r\nConnection: close\r\nContent-Length: 2\r\n\r\nzz")
        reply = s.makefile("rb").read()
        self.assertEqual([p.split(b"HTTP")[0] for p in reply.split(b"\r\n\r\n")[1:]], [b"80", b"0", b"30", b"zz"])
        for i in range(300):
            s = socket.create_connection(("localhost", 8080))
            s.sendall(wire(i % 40))
            s.close()
        s = socket.create_connection(("localhost", 8080), timeout=5)
        s.sendall(wire(50))
        s.shutdown(socket.SHUT_WR)
        self.assertTrue(s.makefile("rb").read().endswith(b"\r\n\r\n50"))

    def test_products(self):
        for tls in (False, True):
            for coding in (None, "gzip, br", "gzip"):
                n, m = RND.randint(5, 50), RND.randint(1, 97)
                s, h, d = ask("GET", f"/json/{n}?m={m}", headers={"Accept-Encoding": coding or "identity"}, tls=tls)
                self.assertEqual(h["Content-Type"], "application/json")
                if coding is None:
                    self.assertIsNone(h["Content-Encoding"])
                else:
                    self.assertEqual(h["Content-Encoding"], "gzip")
                    d = gzip.decompress(d)
                want = [{**p, "total": p["price"] * p["quantity"] * m} for p in PRODUCTS[:n]]
                self.assertEqual(json.loads(d), {"items": want, "count": n})

    def test_documents(self):
        c = http.client.HTTPConnection("localhost", 8080, timeout=10)
        for i in range(400):
            doc, k = {"r": value(6)} if i % 2 else [value(5) for _ in range(i % 12)], RND.choice([0, 1, 2, 7, 999_999_999, RND.randrange(10**9)])
            s, h, d = ask("POST", f"/json?k={k}", json.dumps(doc, ensure_ascii=i % 3 == 0, indent=i % 4 or None).encode(), conn=c)
            self.assertEqual((s, h["Content-Type"]), (200, "application/json"))
            self.assertTrue(same(json.loads(d, object_pairs_hook=unique_keys), reorder(doc, k)))
            self.assertNotIn(b"NaN", d)

    def test_large_and_deep_documents(self):
        deep = 1
        for i in range(32): deep = [deep, i] if i % 2 else {"d": deep}
        full = {"pad": "", "n": list(range(20_000)), "o": {str(i): i for i in range(2000)}}
        full["pad"] = "x" * (1_048_576 - len(json.dumps(full)))
        for doc in (deep, full, {}, []):
            body = json.dumps(doc)
            s, _, d = ask("POST", "/json?k=3", body)
            self.assertEqual(s, 200)
            self.assertTrue(same(json.loads(d), reorder(doc, 3)))
        self.assertIn(b"Arena", ask("POST", "/json?k=0", b'["\\u0041rena"]')[2])

    def test_malformed_documents(self):
        for bad in [b"", b"{", b"[1,]", b"{\"a\":1,}", b"[1", b"{\"a\":[1}", b"[01]", b"[NaN]", b"[Infinity]", b"['a']", b"[1]x", b"[\"\n\"]", b"[+1]", b"[1.]",
                    b"[.5]", b"[\"\\x\"]", b"[\"\\u12\"]", b"[tru]", b"// c\n[]", b"[" * 100_000, b"[1 2]", b"{1:2}", b"{\"a\" 1}", b"[-]", b"[1e]"]:
            self.assertEqual(ask("POST", "/json?k=1", bad)[0], 400, bad[:20])
        for odd in [b"[\"\\ud800\"]", b"[\"\xff\"]", b"[1e999]", b"[1e-999]", b"\xef\xbb\xbf[]", b"1", b"\"a\"", b"{\"a\":1,\"a\":2}"]:
            self.assertIn(ask("POST", "/json?k=1", odd)[0], (200, 400))
        self.assertEqual(ask("POST", "/json?k=1", b"[1,2]")[2], b"[1,2]")

    def test_echo_over_tls(self):
        for n in (0, 1, 1024, 10_240, 102_400):
            body = os.urandom(n)
            s, _, d = ask("POST", "/echo", body, tls=True)
            self.assertTrue(s == 200 and d == body)
            s, _, d = ask("POST", "/echo", iter([body[i:i + 7000] for i in range(0, n, 7000)]), {"Transfer-Encoding": "chunked"}, tls=True)
            self.assertTrue(s == 200 and d == body)

    def test_websocket_echo(self):
        key = base64.b64encode(os.urandom(16))
        s = socket.create_connection(("localhost", 8080), timeout=10)
        self.addCleanup(s.close)
        s.sendall(b"GET /ws HTTP/1.1\r\nHost: a\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  b"Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % key)
        head = b""
        while b"\r\n\r\n" not in head:
            head += s.recv(4096)
        want = base64.b64encode(hashlib.sha1(key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest())
        self.assertTrue(head.startswith(b"HTTP/1.1 101 ") and b"Sec-WebSocket-Accept: " + want in head)
        for op, payload in ((1, b"hello"), (2, os.urandom(256))):
            mask, n = os.urandom(4), len(payload)
            length = bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + n.to_bytes(2, "big")
            s.sendall(bytes([0x80 | op]) + length + mask
                      + bytes(b ^ mask[i % 4] for i, b in enumerate(payload)))
            head = 2 if n < 126 else 4
            got = b""
            while len(got) < head + n:
                got += s.recv(4096)
            self.assertEqual((got[0] & 0x0f, got[head:]), (op, payload))

    def test_http2_on_the_ports_the_profiles_use(self):
        for url in ("http://localhost:8082/baseline2?a=13&b=42", "http://localhost:8082/json/1?m=1"):
            out = subprocess.run(["curl", "-s", "--http2-prior-knowledge", "-o", "/dev/null",
                                  "-w", "%{http_version} %{http_code}", url],
                                 capture_output=True, timeout=30)
            self.assertEqual(out.stdout, b"2 200", url)
        out = subprocess.run(["curl", "-sk", "--http2", "https://localhost:8443/baseline2?a=13&b=42",
                              "-w", " %{http_version}"], capture_output=True, timeout=30)
        self.assertEqual(out.stdout, b"55 2")

    def test_the_h2_ports_serve_the_json_workload(self):
        out = subprocess.run(["curl", "-s", "--http2-prior-knowledge",
                              "http://localhost:8082/json/3?m=5"], capture_output=True, timeout=30)
        page = json.loads(out.stdout)
        self.assertEqual(page["count"], 3)
        for item in page["items"]:
            self.assertEqual(item["total"], item["price"] * item["quantity"] * 5)

    def test_static_files(self):
        for name, kind in (("reset.css", "text/css"), ("app.js", "text/javascript"),
                           ("manifest.json", "application/json")):
            out = subprocess.run(["curl", "-sk", "--http2", "-o", "/dev/null", "-w",
                                  "%{http_code}|%{content_type}|%{size_download}",
                                  f"https://localhost:8443/static/{name}"],
                                 capture_output=True, timeout=30)
            code, got, size = out.stdout.decode().split("|")
            self.assertEqual(code, "200", name)
            self.assertTrue(got.startswith(kind), got)
            self.assertGreater(int(size), 0, name)
        # The file beside it, where the client takes one.
        out = subprocess.run(["curl", "-sk", "--http2", "-H", "Accept-Encoding: gzip", "-o",
                              "/dev/null", "-w", "%{content_type}|%{size_download}", "-D", "-",
                              "https://localhost:8443/static/reset.css"],
                             capture_output=True, timeout=30)
        self.assertIn(b"content-encoding: gzip", out.stdout)
        # Nothing outside the directory, and nothing that is not there.
        for path in ("/static/nothing.txt", "/static/../dataset.json",
                     "/static/%2e%2e/dataset.json", "/static//etc/passwd"):
            out = subprocess.run(["curl", "-sk", "--http2", "--path-as-is", "-o", "/dev/null",
                                  "-w", "%{http_code}", "https://localhost:8443" + path],
                                 capture_output=True, timeout=30)
            self.assertEqual(out.stdout, b"404", path)

    def test_unary_grpc(self):
        """GetSum over h2c on 8080 and over TLS on 8443, with the trailers gRPC ends on."""
        message = bytes([0x08, 107, 0x10, 0x9a, 0x04])
        call = b"\x00" + len(message).to_bytes(4, "big") + message
        with tempfile.NamedTemporaryFile() as req:
            req.write(call)
            req.flush()
            for url in ("--http2-prior-knowledge",
                        "http://localhost:8080/benchmark.BenchmarkService/GetSum"), \
                       ("--http2", "https://localhost:8443/benchmark.BenchmarkService/GetSum"):
                out = subprocess.run(
                    ["curl", "-sk", url[0], url[1], "-D", "-", "-X", "POST",
                     "--data-binary", "@" + req.name,
                     "-H", "content-type: application/grpc", "-H", "te: trailers"],
                    capture_output=True, timeout=30)
                head, _, body = out.stdout.partition(b"\r\n\r\n")
                self.assertIn(b"HTTP/2 200", head)
                self.assertIn(b"content-type: application/grpc", head)
                self.assertIn(b"grpc-status: 0", body)
                # 107 + 538 = 645, as a varint of field 1.
                self.assertEqual(body[:8], b"\x00\x00\x00\x00\x03\x08\x85\x05")

    def test_the_rotating_listener_follows_its_files(self):
        """The TLS section replaces the pair under the server; :9000 serves the new one."""
        def subject():
            out = subprocess.run(["openssl", "s_client", "-connect", "127.0.0.1:9000",
                                  "-servername", "localhost"],
                                 input=b"", capture_output=True, timeout=30)
            sub = subprocess.run(["openssl", "x509", "-noout", "-subject"],
                                 input=out.stdout, capture_output=True, timeout=30)
            return sub.stdout.decode().strip()

        self.assertIn("rotate", subject())
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                        "-subj", "/CN=renewed", "-days", "2",
                        "-out", certs_tls + "/new.crt", "-keyout", certs_tls + "/new.key"],
                       check=True, capture_output=True)
        os.replace(certs_tls + "/new.crt", certs_tls + "/c.pem")
        os.replace(certs_tls + "/new.key", certs_tls + "/k.pem")
        self.assertIn("renewed", subject())
        # Every request across the swap is answered.
        for _ in range(10):
            out = subprocess.run(["curl", "-sk", "-o", "/dev/null", "-w", "%{http_code}",
                                  "https://127.0.0.1:9000/baseline11?a=13&b=42"],
                                 capture_output=True, timeout=30)
            self.assertEqual(out.stdout, b"200")

    def test_tls_offers_http11(self):
        ctx = ssl._create_unverified_context()
        ctx.set_alpn_protocols(["h2", "http/1.1"])
        with ctx.wrap_socket(socket.create_connection(("localhost", 8081))) as s:
            self.assertEqual((s.selected_alpn_protocol(), s.version()), ("http/1.1", "TLSv1.3"))

    def test_other_loopback_addresses_and_idle_time(self):
        s = socket.create_connection(("127.0.0.32", 8080), timeout=10)
        time.sleep(6)
        s.sendall(b"GET /baseline11?a=1&b=2 HTTP/1.1\r\nHost: a\r\n\r\n")
        self.assertTrue(s.recv(4096).endswith(b"3"))


class ParseRoute(unittest.TestCase):
    """POST /parse, the route HttpArena's parser attacks need."""

    def test_the_shapes_a_form_arrives_in_are_read(self):
        for kind, body, want in [
            ("application/x-www-form-urlencoded", b"a=1&b=hello+world&c=%2Fp%2F", b"form 3"),
            ("application/json", b'{"a":1,"b":[1,2,3]}', b"json 2"),
            ("multipart/form-data; boundary=X",
             b"--X\r\nContent-Disposition: form-data; name=\"f\"\r\n\r\nx\r\n" * 3 + b"--X--\r\n",
             b"multipart 3"),
        ]:
            code, _, body_out = ask("POST", "/parse", body, {"Content-Type": kind})
            self.assertEqual(code, 200, kind)
            self.assertTrue(body_out.startswith(want), (kind, body_out))

    def test_a_body_that_costs_more_than_it_says_is_turned_away(self):
        part = b"--X\r\nContent-Disposition: form-data; name=\"f\"\r\n\r\nx\r\n"
        for kind, body in [
            ("application/x-www-form-urlencoded", b"&".join(b"k%d=1" % i for i in range(100000))),
            ("application/json", b"[" * 100000 + b"]" * 100000),
            ("application/json", b'{"n":' + b"9" * 100000 + b"}"),
            ("multipart/form-data; boundary=X", part * 50000 + b"--X--\r\n"),
        ]:
            code, _, _ = ask("POST", "/parse", body, {"Content-Type": kind})
            self.assertEqual(code, 413, (kind, len(body)))

    def test_a_compressed_body_is_inflated_and_a_bomb_is_not(self):
        import gzip
        import zlib
        small = gzip.compress(b'{"a":1,"b":[1,2,3]}', 6)
        code, _, out = ask("POST", "/parse", small,
                           {"Content-Type": "application/json", "Content-Encoding": "gzip"})
        self.assertEqual(code, 200)
        self.assertTrue(out.startswith(b"json 2 19"), out)
        for how, bomb in [("gzip", gzip.compress(b"\0" * (1 << 30), 6)),
                          ("deflate", zlib.compress(b"\0" * (1 << 30), 6))]:
            code, _, _ = ask("POST", "/parse", bomb,
                             {"Content-Type": "application/octet-stream",
                              "Content-Encoding": how})
            self.assertEqual(code, 413, how)


if __name__ == "__main__":
    unittest.main()
