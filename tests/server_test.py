"""Drives a built `live.main` over real sockets: python3 tests/server_test.py /path/to/live

ENGINE=epoll tests the epoll engine; without it the server must be on io_uring. PORT moves both ports.
"""
import base64, hashlib, http.server, io, os, resource, shutil, select, signal, socket, ssl, subprocess, sys, tempfile, threading, time, unittest

BIN = os.path.abspath(sys.argv.pop(1))
PORT = int(os.environ.get("PORT", 18190))
TLS_PORT = PORT + 1
H2_PORT = PORT + 2
ENGINE = os.environ.get("ENGINE", "io_uring")


def setUpModule():
    global proc, tmp
    tmp = tempfile.TemporaryDirectory()
    cert, key = tmp.name + "/c.pem", tmp.name + "/k.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
                    "-subj", "/CN=localhost", "-days", "2", "-out", cert, "-keyout", key], check=True, capture_output=True)
    proc = subprocess.Popen([BIN], env={**os.environ, "PORT": str(PORT), "TLS_PORT": str(TLS_PORT), "H2_PORT": str(H2_PORT), "CERT": cert, "KEY": key,
                                            "SSL_CERT_FILE": cert, "FILES": tmp.name + "/files"})
    for _ in range(50):
        try:
            return socket.create_connection(("127.0.0.1", PORT)).close()
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("server did not start")


def tearDownModule():
    proc.send_signal(signal.SIGTERM)
    assert proc.wait(5) == 0
    tmp.cleanup()


def open_in(pid):
    """What the process has open; a descriptor may close while it is looked at."""
    found = []
    for fd in os.listdir(f"/proc/{pid}/fd"):
        try:
            found.append(os.readlink(f"/proc/{pid}/fd/{fd}"))
        except FileNotFoundError:
            pass
    return found


def worker():
    """The one worker. The helpers are the server's children too, and have no event loop."""
    with open(f"/proc/{proc.pid}/task/{proc.pid}/children") as f:
        return " ".join(pid for pid in f.read().split() if any("eventpoll" in link for link in open_in(pid)))


def links():
    return open_in(worker())


class Setup(unittest.TestCase):
    def test_engine(self):
        self.assertEqual(any("io_uring" in link for link in links()), ENGINE != "epoll")


def post(body, close=False):
    return b"POST /echo HTTP/1.1\r\nHost: a\r\n%sContent-Length: %d\r\n\r\n" % (b"Connection: close\r\n" if close else b"", len(body)) + body


def read_reply(f):
    status = int(f.readline().split()[1])
    length = 0
    while (line := f.readline()) != b"\r\n":
        assert line, "stream ended inside a head"
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":")[1])
    body = f.read(length)
    assert len(body) == length
    return status, body


def talk(s, wire, count):
    """Sends `wire` while reading, on one thread: a Python TLS socket cannot do both on two."""
    s.setblocking(False)
    out, got, replies, deadline = memoryview(wire), bytearray(), [], time.time() + 20
    while len(replies) < count:
        assert time.time() < deadline, "timed out"
        idle = True
        try:
            if out:
                out, idle = out[s.send(out[:16384]):], False
        except (BlockingIOError, ssl.SSLWantReadError, ssl.SSLWantWriteError):
            pass
        try:
            chunk = s.recv(1 << 18)
            assert chunk, "stream ended early"
            got += chunk
            idle = False
        except (BlockingIOError, ssl.SSLWantReadError, ssl.SSLWantWriteError):
            pass
        while (end := got.find(b"\r\n\r\n")) >= 0:
            need = end + 4 + int(got[:end].lower().split(b"content-length: ")[1].split(b"\r")[0])
            if len(got) < need:
                break
            replies.append(read_reply(io.BytesIO(got[:need])))
            del got[:need]
        if idle:
            select.select([s], [s] if out else [], [], 0.05)
    return replies


class Plain(unittest.TestCase):
    port = PORT

    def connect(self):
        s = socket.create_connection(("127.0.0.1", self.port), timeout=10)
        self.addCleanup(s.close)
        return s

    def test_request_one_byte_at_a_time(self):
        s = self.connect()
        for b in post(b"hello") + post(b"again"):
            s.sendall(bytes([b]))
        f = s.makefile("rb")
        self.assertEqual([read_reply(f), read_reply(f)], [(200, b"hello"), (200, b"again")])

    def test_body_larger_than_the_read_buffer(self):
        s, body = self.connect(), os.urandom(1_000_000)
        for _ in range(3):
            self.assertTrue(talk(s, post(body), 1) == [(200, body)])

    def test_pipelined_requests_cut_anywhere(self):
        want = [os.urandom(i * 37 % 5000) for i in range(300)]
        self.assertTrue(talk(self.connect(), b"".join(map(post, want)), 300) == [(200, b) for b in want])

    def test_slow_reader_gets_everything(self):
        s = self.connect()
        s.sendall(b"GET /big HTTP/1.1\r\nHost: a\r\n\r\n" * 200)
        time.sleep(0.5)
        self.assertTrue(talk(s, b"", 200) == [(200, b"x" * 100_000)] * 200)

    def test_a_client_that_never_reads_is_held_back(self):
        s, one, sent = self.connect(), post(b"y" * 50_000), 0
        s.settimeout(1)
        wire = memoryview(one * 800)
        with self.assertRaises(TimeoutError):
            while sent < len(wire):
                sent += s.send(wire[sent:sent + 16384])
        # What it did send is still answered. A TLS write that timed out must be repeated as it was.
        rest = len(one) - sent % len(one)
        count = (sent + rest) // len(one)
        replies = talk(s, bytes(wire[sent:sent + max(rest, 16384)]), count)
        self.assertTrue(replies[:count] == [(200, b"y" * 50_000)] * count)

    def test_clients_that_vanish(self):
        before = worker()
        for i in range(200):
            s = self.connect()
            s.sendall(b"GET /big HTTP/1.1\r\nHost: a\r\n\r\n" * (i % 20) + b"GET /b")
            s.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b"\1\0\0\0\0\0\0\0")
            s.close()
        self.assertTrue(talk(self.connect(), post(b"alive"), 1) == [(200, b"alive")])
        time.sleep(0.5)
        self.assertLess(len(links()), 40)
        self.assertEqual(worker(), before, "the worker died")

    def test_waiting_requests(self):
        def ask(ms, body):
            return b"POST /wait/%d HTTP/1.1\r\nHost: a\r\nContent-Length: %d\r\n\r\n" % (ms, len(body)) + body
        before, start = worker(), time.monotonic()
        crowd = [(self.connect(), 20 + i * 7 % 300) for i in range(100)]
        for s, ms in crowd:
            s.sendall(ask(ms, b"%d" % ms) + post(b"next") + ask(1, b""))
        for s, ms in crowd:
            self.assertEqual(talk(s, b"", 3), [(200, b"%d:%d" % (ms, ms)), (200, b"next"), (200, b"1:")])
        self.assertLess(time.monotonic() - start, 5)
        # A wait after a large response, more input during a wait, and clients that do not stay.
        s = self.connect()
        s.sendall(b"GET /big HTTP/1.1\r\nHost: a\r\n\r\n" * 30 + ask(5, b"x"))
        time.sleep(0.2)
        self.assertEqual(talk(s, post(b"z" * 900_000), 32)[30:], [(200, b"5:x"), (200, b"z" * 900_000)])
        for i in range(100):
            s = self.connect()
            s.sendall(ask(i, b"gone"))
            s.close()
        time.sleep(0.3)
        self.assertEqual(talk(self.connect(), ask(3, b"y"), 1), [(200, b"3:y")])
        self.assertEqual(worker(), before, "the worker died")

    def test_reply_after_the_client_stops_sending(self):
        s = self.connect()
        s.sendall(post(b"bye"))
        if type(self) is Plain:
            s.shutdown(socket.SHUT_WR)
        self.assertEqual(read_reply(s.makefile("rb")), (200, b"bye"))

    def test_connection_close(self):
        s = self.connect()
        s.sendall(post(b"end", close=True))
        f = s.makefile("rb")
        self.assertEqual(read_reply(f), (200, b"end"))
        self.assertEqual(f.read(), b"")

    def test_unfinished_request_times_out(self):
        s = self.connect()
        s.sendall(b"GET /big HTTP/1.1\r\nHos")
        start = time.time()
        try:
            self.assertEqual(s.recv(1), b"")
        except (ConnectionError, ssl.SSLError):
            pass
        self.assertTrue(1 < time.time() - start < 6)

    def test_a_trap_ends_one_worker_and_not_the_server(self):
        s = self.connect()
        s.sendall(b"GET /trap HTTP/1.1\r\nHost: a\r\n\r\n")
        try:
            self.assertEqual(s.recv(1), b"")
        except (ConnectionError, ssl.SSLError):
            pass
        s = self.connect()
        s.sendall(post(b"back"))
        self.assertEqual(read_reply(s.makefile("rb")), (200, b"back"))


def ws_open(s, path=b"/ws"):
    key = base64.b64encode(os.urandom(16))
    s.sendall(b"GET %s HTTP/1.1\r\nHost: a\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
              b"Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (path, key))
    head = b""
    while b"\r\n\r\n" not in head:
        chunk = s.recv(4096)
        assert chunk, "stream ended during the upgrade"
        head += chunk
    want = base64.b64encode(hashlib.sha1(key + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest())
    return head, want


def ws_frame(op, payload, fin=True):
    key, head = os.urandom(4), bytes([(0x80 if fin else 0) | op])
    n = len(payload)
    if n < 126:
        head += bytes([0x80 | n])
    elif n < 65536:
        head += bytes([0x80 | 126]) + n.to_bytes(2, "big")
    else:
        head += bytes([0x80 | 127]) + n.to_bytes(8, "big")
    return head + key + bytes(b ^ key[i % 4] for i, b in enumerate(payload))


def ws_read(s):
    def need(n):
        got = b""
        while len(got) < n:
            chunk = s.recv(n - len(got))
            assert chunk, "stream ended inside a frame"
            got += chunk
        return got
    first, second = need(2)
    n = second & 0x7f
    if n == 126:
        n = int.from_bytes(need(2), "big")
    elif n == 127:
        n = int.from_bytes(need(8), "big")
    assert not second & 0x80, "a server frame is never masked"
    return first & 0x0f, need(n) if n else b""


def curl(*args):
    out = subprocess.run(["curl", "-s", "--http2-prior-knowledge", *args],
                         capture_output=True, timeout=30)
    return out.returncode, out.stdout


@unittest.skipUnless(shutil.which("curl"), "curl is not installed")
def grpc_request(a, b):
    """A unary GetSum call: the five-byte gRPC frame and a SumRequest."""
    def varint(n):
        out = b""
        while n >= 128:
            out += bytes([(n & 0x7f) | 0x80])
            n >>= 7
        return out + bytes([n])
    message = b"\x08" + varint(a) + b"\x10" + varint(b)
    return b"\x00" + len(message).to_bytes(4, "big") + message


def grpc_reply(body):
    """The number field 1 of the SumReply carries."""
    assert body[0] == 0, body[:8]
    assert int.from_bytes(body[1:5], "big") == len(body) - 5, body[:8]
    assert body[5] == 0x08, body[:8]
    n = 0
    shift = 0
    for byte in body[6:]:
        n |= (byte & 0x7f) << shift
        shift += 7
        if not byte & 0x80:
            break
    return n


@unittest.skipUnless(shutil.which("curl"), "curl is not installed")
class Grpc(unittest.TestCase):
    """Unary gRPC over h2c and over TLS, as HttpArena's two profiles ask for it."""

    METHOD = "/benchmark.BenchmarkService/GetSum"

    def call(self, url, a, b):
        with tempfile.NamedTemporaryFile() as req, tempfile.NamedTemporaryFile() as hdr:
            req.write(grpc_request(a, b))
            req.flush()
            out = subprocess.run(
                ["curl", "-sk", "--max-time", "30", "-X", "POST",
                 "--data-binary", "@" + req.name,
                 "-H", "content-type: application/grpc", "-H", "te: trailers",
                 "-D", hdr.name, "-o", "-", "-w", "%{http_version}"] + url,
                capture_output=True, timeout=60)
            self.assertEqual(out.returncode, 0, out.stderr)
            body, _, version = out.stdout.rpartition(b"2")
            return body, hdr.read().decode("latin-1")

    def test_sum_over_h2c(self):
        body, head = self.call(["--http2-prior-knowledge",
                                f"http://127.0.0.1:{PORT}{self.METHOD}"], 107, 538)
        self.assertIn("HTTP/2 200", head)
        self.assertIn("content-type: application/grpc", head)
        self.assertIn("grpc-status: 0", head)
        self.assertEqual(grpc_reply(body), 645)

    def test_sum_over_tls(self):
        body, head = self.call(["--http2", f"https://127.0.0.1:{H2_PORT}{self.METHOD}"], 310, 901)
        self.assertIn("HTTP/2 200", head)
        self.assertIn("grpc-status: 0", head)
        self.assertEqual(grpc_reply(body), 1211)

    def test_a_call_that_is_not_grpc(self):
        out = subprocess.run(
            ["curl", "-s", "--http2-prior-knowledge", "-o", "/dev/null", "-w", "%{http_code}",
             "-X", "POST", "--data-binary", "x",
             f"http://127.0.0.1:{PORT}{self.METHOD}"],
            capture_output=True, timeout=60)
        self.assertEqual(out.stdout, b"415")


class Http2(unittest.TestCase):
    """The cleartext side of HTTP/2, against the client the leaderboard validates with."""

    def url(self, path):
        return f"http://127.0.0.1:{PORT}{path}"

    def test_prior_knowledge_negotiates_http2(self):
        code, out = curl("-o", "/dev/null", "-w", "%{http_version} %{http_code}",
                         self.url("/sum?a=13&b=42"))
        self.assertEqual((code, out), (0, b"2 200"))

    def test_the_answer_and_its_fields(self):
        code, out = curl("-i", self.url("/sum?a=13&b=42"))
        self.assertEqual(code, 0)
        head, _, body = out.partition(b"\r\n\r\n")
        self.assertTrue(head.startswith(b"HTTP/2 200"), head)
        self.assertIn(b"content-type: text/plain; charset=utf-8", head)
        self.assertIn(b"content-length: 2", head)
        self.assertIn(b"\r\ndate: ", head)
        self.assertEqual(body, b"55")

    def test_a_body_over_streams(self):
        payload = os.urandom(300_000)
        with tempfile.NamedTemporaryFile() as f:
            f.write(payload)
            f.flush()
            code, out = curl("--data-binary", "@" + f.name, self.url("/echo"))
        self.assertEqual((code, len(out)), (0, len(payload)))
        self.assertEqual(out, payload)

    def test_the_same_port_still_speaks_http11(self):
        out = subprocess.run(["curl", "-s", "-o", "/dev/null", "-w", "%{http_version}",
                              self.url("/sum?a=1&b=2")], capture_output=True, timeout=30)
        self.assertEqual(out.stdout, b"1.1")

    def test_tls_picks_http2_only_where_it_is_offered(self):
        def alpn(port, offer):
            ctx = ssl._create_unverified_context()
            ctx.set_alpn_protocols(offer)
            with ctx.wrap_socket(socket.create_connection(("127.0.0.1", port))) as s:
                return s.selected_alpn_protocol()
        self.assertEqual(alpn(H2_PORT, ["h2", "http/1.1"]), "h2")
        self.assertEqual(alpn(H2_PORT, ["http/1.1"]), "http/1.1")
        # The HTTP/1.1 port never names h2, whatever the client offers.
        self.assertEqual(alpn(TLS_PORT, ["h2", "http/1.1"]), "http/1.1")

    def test_http2_over_tls(self):
        out = subprocess.run(["curl", "-sk", "--http2", "-o", "/dev/null", "-w", "%{http_version} %{http_code}",
                              f"https://127.0.0.1:{H2_PORT}/sum?a=13&b=42"], capture_output=True, timeout=30)
        self.assertEqual(out.stdout, b"2 200")

    def test_a_route_that_is_not_there(self):
        code, out = curl("-o", "/dev/null", "-w", "%{http_code}", self.url("/nowhere"))
        self.assertEqual((code, out), (0, b"404"))


class WebSocket(unittest.TestCase):
    def connect(self):
        s = socket.create_connection(("127.0.0.1", PORT), timeout=10)
        self.addCleanup(s.close)
        head, want = ws_open(s)
        self.assertTrue(head.startswith(b"HTTP/1.1 101 "), head[:40])
        self.assertIn(b"Sec-WebSocket-Accept: " + want + b"\r\n", head)
        return s

    def test_text_and_binary_echo(self):
        s = self.connect()
        for op, payload in ((1, b"hello"), (2, os.urandom(256)), (1, b"x" * 70000)):
            s.sendall(ws_frame(op, payload))
            self.assertEqual(ws_read(s), (op, payload))

    def test_a_guard_that_waits_and_what_each_connection_keeps(self):
        rooms = {}
        for user in (b"ada", b"eve"):
            s = socket.create_connection(("127.0.0.1", PORT), timeout=10)
            self.addCleanup(s.close)
            head, _ = ws_open(s, b"/in/room?user=" + user)
            self.assertTrue(head.startswith(b"HTTP/1.1 101 "), head[:40])
            self.assertIn(b"X-User: " + user, head)
            rooms[user] = s
        for want in (b" 1", b" 1 2", b" 1 2 3"):
            for user, s in rooms.items():
                s.sendall(ws_frame(1, want[-1:]))
                self.assertEqual(ws_read(s), (1, user + want))
        # The first message may come along with the upgrade.
        s = socket.create_connection(("127.0.0.1", PORT), timeout=10)
        self.addCleanup(s.close)
        s.sendall(b"GET /in/room?user=bob HTTP/1.1\r\nHost: a\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  b"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n" + ws_frame(1, b"hi"))
        head = b""
        while not head.endswith(b"\r\n\r\n"): head += s.recv(1)
        self.assertEqual(ws_read(s), (1, b"bob hi"))
        for path, status in ((b"/in/room", 401), (b"/in/private/hello.txt", 401), (b"/in/private/hello.txt?user=ada", 200)):
            s = socket.create_connection(("127.0.0.1", PORT), timeout=10)
            self.addCleanup(s.close)
            s.sendall(b"GET " + path + b" HTTP/1.1\r\nHost: a\r\n\r\n")
            self.assertEqual(read_reply(s.makefile("rb"))[0], status)

    def test_five_messages_in_a_burst(self):
        s = self.connect()
        want = [os.urandom(8).hex().encode() for _ in range(5)]
        s.sendall(b"".join(ws_frame(1, w) for w in want))
        self.assertEqual([ws_read(s)[1] for _ in want], want)

    def test_ping_and_clean_close(self):
        s = self.connect()
        s.sendall(ws_frame(9, b"hi"))
        self.assertEqual(ws_read(s), (10, b"hi"))
        s.sendall(ws_frame(8, (1000).to_bytes(2, "big") + b"validate done"))
        self.assertEqual(ws_read(s), (8, (1000).to_bytes(2, "big")))

    def test_a_plain_request_to_the_route_is_refused(self):
        s = socket.create_connection(("127.0.0.1", PORT), timeout=10)
        self.addCleanup(s.close)
        s.sendall(b"GET /ws HTTP/1.1\r\nHost: a\r\n\r\n")
        status = int(s.recv(4096).split()[1])
        self.assertTrue(400 <= status < 500, status)

    def test_the_server_is_well_after_all_that(self):
        s = self.connect()
        s.sendall(ws_frame(1, b"health"))
        self.assertEqual(ws_read(s), (1, b"health"))


class Tls(Plain):
    port = TLS_PORT

    def connect(self):
        ctx = ssl.create_default_context()
        ctx.check_hostname, ctx.verify_mode = False, ssl.CERT_NONE  # self-signed, made above
        s = ctx.wrap_socket(super().connect())
        self.addCleanup(s.close)
        return s

    def test_clients_that_do_not_speak_tls(self):
        before = worker()
        for junk in (b"GET / HTTP/1.1\r\nHost: a\r\n\r\n", os.urandom(3000), b"\x16\x03\x01\x40\x00" + bytes(200)):
            with socket.create_connection(("127.0.0.1", TLS_PORT), 5) as s:
                s.sendall(junk)
                s.shutdown(socket.SHUT_WR)
                try:
                    while s.recv(4096): pass
                except ConnectionResetError:
                    pass
        self.assertEqual(worker(), before)

    def test_closed_connections_leave_no_descriptor(self):
        fds = lambda: len(os.listdir(f"/proc/{worker()}/fd"))
        self.connect().close()
        time.sleep(0.3)
        before = fds()
        for _ in range(100):
            with self.connect() as s:
                talk(s, post(b"x" * 20_000), 1)
        time.sleep(0.5)
        self.assertLessEqual(fds(), before + 2)


class Upstream(http.server.BaseHTTPRequestHandler):
    """The other server that `/ask` asks."""
    protocol_version = "HTTP/1.1"
    peers = set()

    def log_message(self, *_):
        pass

    def do_GET(self):
        Upstream.peers.add(self.client_address)
        kind = self.path.split("?")[0]
        body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        if kind == "/junk":
            self.wfile.write(b"SSH-2.0-nothing to see here\r\n\r\n")
            self.close_connection = True
        elif kind == "/slow":
            time.sleep(1.5)
            self.reply(b"late")
        elif kind == "/hang-up":
            self.close_connection = True
        elif kind == "/cut":
            self.wfile.write(b"HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\nshort")
            self.close_connection = True
        elif kind == "/to-the-end":
            self.wfile.write(b"HTTP/1.1 200 OK\r\nX-Seen: end\r\n\r\n" + b"e" * 100_000)
            self.close_connection = True
        elif kind == "/chunked":
            self.wfile.write(b"HTTP/1.1 103 Early Hints\r\nLink: a\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nx-seen: chunks\r\n\r\n")
            for piece in (b"5;note=1\r\nhello\r", b"\n10000\r\n" + b"c" * 65536 + b"\r\n", b"0\r\nTrailer: 1\r\n", b"\r\n"):
                self.wfile.write(piece)
                time.sleep(0.01)
        elif kind == "/huge":
            self.reply(b"h" * 1_000_001)
        elif kind == "/missing":
            self.reply(b"no such thing", 404)
        else:
            said = f"{self.command} {self.path} {self.headers['Host']} {self.headers['X-Asked']} ".encode()
            self.reply(said + body)

    def reply(self, body, status=200):
        self.send_response(status)
        self.send_header("X-Seen", "yes")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    do_POST = do_GET


def read_chunks(f):
    """Reads a chunked body piece by piece, with when each came."""
    while True:
        n = int(f.readline(), 16)
        piece = f.read(n)
        assert f.read(2) == b"\r\n"
        if n == 0:
            return
        yield time.monotonic(), piece


def read_head(f):
    lines = []
    while (line := f.readline()) != b"\r\n":
        assert line, "stream ended inside a head"
        lines.append(line.strip().lower())
    return lines


class Waits(unittest.TestCase):
    """Streams, requests to other servers and tasks, over every way a request can come."""

    @classmethod
    def setUpClass(cls):
        cls.upstream = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Upstream)
        cls.base = f"http://127.0.0.1:{cls.upstream.server_port}"
        threading.Thread(target=cls.upstream.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        cls.upstream.shutdown()
        cls.upstream.server_close()

    def setUp(self):
        self.before = worker()

    def tearDown(self):
        self.assertEqual(worker(), self.before, "the worker died")

    def connect(self):
        s = socket.create_connection(("127.0.0.1", PORT), timeout=10)
        self.addCleanup(s.close)
        return s

    def get(self, s, path, fields=b"", method=b"GET", body=b""):
        s.sendall(b"%s %s HTTP/1.1\r\nHost: a\r\nContent-Length: %d\r\n%s\r\n" % (method, path, len(body), fields) + body)
        return s.makefile("rb")

    def ask(self, path, fields=b"", **more):
        url = path if path.startswith("http") else self.base + path
        return read_reply(self.get(self.connect(), b"/ask" + more.pop("query", b""), b"X-Url: %s\r\n" % url.encode() + fields, **more))

    # ---- streams

    def test_a_stream_comes_as_it_is_written(self):
        s = self.connect()
        f = self.get(s, b"/count/5?ms=60")
        head = read_head(f)
        self.assertIn(b"transfer-encoding: chunked", head)
        self.assertIn(b"x-kind: counted", head)
        self.assertFalse([h for h in head if h.startswith(b"content-length")])
        pieces = list(read_chunks(f))
        self.assertEqual([p for _, p in pieces], [b"line %d\n" % i for i in range(5)])
        self.assertGreater(pieces[-1][0] - pieces[0][0], 0.2)
        # The connection is there for the next request.
        self.assertEqual(talk(s, post(b"next"), 1), [(200, b"next")])

    def test_streams_and_plain_requests_in_one_pipeline(self):
        s = self.connect()
        s.sendall(b"GET /count/3 HTTP/1.1\r\nHost: a\r\n\r\n" * 3 + post(b"last"))
        f = s.makefile("rb")
        for _ in range(3):
            read_head(f)
            self.assertEqual(b"".join(p for _, p in read_chunks(f)), b"line 0\nline 1\nline 2\n")
        self.assertEqual(read_reply(f), (200, b"last"))

    def test_an_empty_stream_and_a_head_request(self):
        s = self.connect()
        f = self.get(s, b"/count/0")
        read_head(f)
        self.assertEqual(list(read_chunks(f)), [])
        self.get(s, b"/count/3", method=b"HEAD")
        self.assertIn(b"transfer-encoding: chunked", read_head(f))
        self.assertEqual(talk(s, post(b"next"), 1), [(200, b"next")])

    def test_a_stream_to_an_old_client_ends_with_the_connection(self):
        s = self.connect()
        s.sendall(b"GET /count/3?ms=5 HTTP/1.0\r\n\r\n")
        f = s.makefile("rb")
        self.assertIn(b"connection: close", read_head(f))
        self.assertEqual(f.read(), b"line 0\nline 1\nline 2\n")

    def test_a_slow_client_holds_its_stream_back(self):
        written = lambda: read_reply(self.get(self.connect(), b"/flooded"))[1]
        s = self.connect()
        f = self.get(s, b"/flood/2000")
        time.sleep(0.5)
        first = int(written())
        time.sleep(0.3)
        self.assertEqual(int(written()), first, "written to a client that is not reading")
        read_head(f)
        self.assertEqual(sum(len(p) for _, p in read_chunks(f)), 2000 * 65_536)

    def test_clients_that_leave_in_the_middle(self):
        before = len(links())  # with the connections kept to the other server
        for path in (b"/count/1000?ms=5", b"/flood/100000", b"/count/1000?ms=1"):
            for _ in range(20):
                s = self.connect()
                self.get(s, path).readline()
                s.close()
        time.sleep(1)
        self.assertLessEqual(len(links()), before + 2)

    def test_streams_over_http2(self):
        code, out = curl(f"http://127.0.0.1:{PORT}/count/4?ms=20")
        self.assertEqual((code, out), (0, b"".join(b"line %d\n" % i for i in range(4))))
        code, out = curl("-o", "/dev/null", "-w", "%{size_download}", f"http://127.0.0.1:{PORT}/flood/300")
        self.assertEqual((code, out), (0, b"%d" % (300 * 65_536)))
        code, out = curl("-I", f"http://127.0.0.1:{PORT}/count/4?ms=20")
        self.assertTrue(out.startswith(b"HTTP/2 200"), out)
        code, out = curl(f"http://127.0.0.1:{PORT}/count/0")
        self.assertEqual((code, out), (0, b""))

    def test_waits_over_http2_do_not_hold_the_connection(self):
        base = f"http://127.0.0.1:{PORT}"
        args = ["-Z"]
        for ms in (600, 500, 400, 300, 200, 100):
            args += ["-d", f"b{ms}", f"{base}/wait/{ms}", "--next", "-s", "--http2-prior-knowledge"] if ms != 100 else ["-d", "b100", f"{base}/wait/100"]
        start = time.monotonic()
        code, out = curl(*args)
        self.assertEqual(code, 0)
        for ms in (600, 500, 400, 300, 200, 100):
            self.assertIn(b"%d:b%d" % (ms, ms), out)
        self.assertTrue(0.6 <= time.monotonic() - start < 1.5, "the waits were taken one after another, or not at all")

    def test_a_stream_over_tls(self):
        out = subprocess.run(["curl", "-sk", "--http2", f"https://127.0.0.1:{H2_PORT}/count/3?ms=10",
                              f"https://127.0.0.1:{TLS_PORT}/count/3?ms=10"], capture_output=True, timeout=30)
        self.assertEqual(out.stdout, b"line 0\nline 1\nline 2\n" * 2)

    # ---- other servers

    def test_what_is_asked_and_answered(self):
        host = self.base[7:].encode()
        self.assertEqual(self.ask("/a/b?c=d"), (200, b"GET /a/b?c=d " + host + b" yes "))
        self.assertEqual(self.ask("/p", method=b"POST", body=b"body" * 50_000), (200, b"POST /p " + host + b" yes " + b"body" * 50_000))
        self.assertEqual(self.ask(self.base), (200, b"GET / " + host + b" yes "))
        self.assertEqual(self.ask("/missing"), (200, b"no such thing"))

    def test_every_way_a_body_can_end(self):
        self.assertEqual(self.ask("/chunked"), (200, b"hello" + b"c" * 65_536))
        self.assertEqual(self.ask("/to-the-end"), (200, b"e" * 100_000))

    def test_why_there_is_no_answer(self):
        with socket.create_server(("127.0.0.1", 0)) as closed:
            nobody = closed.getsockname()[1]
        for path, why in (("/junk", b"not HTTP"), ("/cut", b"closed before the whole answer"), ("/hang-up", b"closed before it answered"),
                          ("/huge", b"too large"), (f"http://127.0.0.1:{nobody}/", b"cannot connect"),
                          ("http://no-such-host.invalid/", b"unknown host"), ("ftp://a/", b"unknown host"), ("http://user:pw@a/", b"unknown host"),
                          (f"https://127.0.0.1:{self.upstream.server_port}/", b"TLS handshake failed"),
                          (f"https://127.0.0.1:{TLS_PORT}/sum", b"certificate is not valid")):
            status, body = self.ask(path)
            self.assertEqual(status, 502, path)
            self.assertIn(why, body, path)
        start = time.monotonic()
        self.assertEqual(self.ask("/slow", query=b"?ms=200"), (502, b"timed out"))
        self.assertLess(time.monotonic() - start, 1)

    def test_a_certificate_for_the_name(self):
        self.assertEqual(self.ask(f"https://localhost:{TLS_PORT}/sum?a=2&b=3"), (200, b"5"))

    def test_connections_are_used_again(self):
        self.ask("/warm")
        Upstream.peers.clear()
        for _ in range(30):
            self.assertEqual(self.ask("/x")[0], 200)
        self.assertLessEqual(len(Upstream.peers), 2)

    def test_many_at_once_and_others_meanwhile(self):
        start = time.monotonic()
        crowd = [self.get(self.connect(), b"/ask", b"X-Url: %s/slow\r\n" % self.base.encode()) for _ in range(40)]
        self.assertEqual(talk(self.connect(), post(b"meanwhile"), 1), [(200, b"meanwhile")])
        self.assertLess(time.monotonic() - start, 1)
        self.assertEqual([read_reply(f) for f in crowd], [(200, b"late")] * 40)
        self.assertLess(time.monotonic() - start, 6)

    def test_askers_that_leave(self):
        for _ in range(30):
            s = self.connect()
            self.get(s, b"/ask", b"X-Url: %s/slow\r\n" % self.base.encode())
            s.close()
        time.sleep(2)
        self.assertEqual(self.ask("/x")[0], 200)
        self.assertLess(len(links()), 80)  # up to 64 are kept for later

    def test_asking_over_http2(self):
        code, out = curl("-H", f"X-Url: {self.base}/h2", f"http://127.0.0.1:{PORT}/ask")
        self.assertEqual((code, out.split()[:2]), (0, [b"GET", b"/h2"]))

    # ---- tasks

    def task(self, name, body=b"", s=None):
        return self.get(s or self.connect(), b"/task/" + name, method=b"POST", body=body)

    def test_a_task_and_its_answer(self):
        blob = os.urandom(900_000)
        self.assertEqual(read_reply(self.task(b"echo", blob)), (200, blob))
        self.assertEqual(read_reply(self.task(b"echo")), (200, b""))
        f = self.task(b"none")
        self.assertEqual(f.readline(), b"HTTP/1.1 500 Internal Server Error\r\n")
        self.assertIn(b"X-Why: no task none\r\n", f.read(300))

    def test_slow_tasks_do_not_hold_the_worker(self):
        start = time.monotonic()
        crowd = [self.task(b"slow", b"%d" % i) for i in range(6)]
        self.assertEqual(talk(self.connect(), post(b"meanwhile"), 1), [(200, b"meanwhile")])
        self.assertLess(time.monotonic() - start, 0.25)
        self.assertEqual([read_reply(f) for f in crowd], [(200, b"%d" % i) for i in range(6)])
        self.assertTrue(0.85 < time.monotonic() - start < 2, "two helpers take six tasks of 0.3 s in 0.9 s")

    def test_a_task_that_traps(self):
        status, why = read_reply(self.task(b"trap"))
        self.assertEqual(status, 503)
        self.assertIn(b"helper stopped", why)
        time.sleep(0.3)
        self.assertEqual([read_reply(self.task(b"echo", b"back")) for _ in range(4)], [(200, b"back")] * 4)

    # ---- the rest

    def test_random_bytes_and_the_time(self):
        seen = {read_reply(self.get(self.connect(), b"/random"))[1] for _ in range(5)}
        self.assertEqual(len(seen), 5)
        blocks = [s[i:i + 64] for s in seen for i in range(0, 10_000, 64)]
        self.assertEqual(len(set(blocks)), len(blocks))
        self.assertAlmostEqual(int(read_reply(self.get(self.connect(), b"/now"))[1]), time.time(), delta=2)


class Disk(unittest.TestCase):
    """What is kept in memory follows the disk."""

    def setUp(self):
        self.dir = tmp.name + "/files"
        shutil.rmtree(self.dir, ignore_errors=True)
        os.mkdir(self.dir)
        s = socket.create_connection(("127.0.0.1", PORT), timeout=10)
        self.addCleanup(s.close)
        self.f = s.makefile("rwb")

    def write(self, name, data):
        with open(self.dir + "/" + name, "wb") as f: f.write(data)

    def ask(self, name, more=b""):
        self.f.write(b"GET /disk/" + name.encode() + b" HTTP/1.1\r\nHost: a\r\n" + more + b"\r\n")
        self.f.flush()
        return read_reply(self.f)

    def test_every_change_is_seen_by_the_next_request(self):
        self.write("a.txt", b"one")
        for rest in (0, 0.03):
            for i in range(20):
                time.sleep(rest)
                self.assertEqual(self.ask("a.txt"), self.ask("a.txt"))
                self.write("a.txt", b"%03d" % i)  # in place, of the same length
                self.assertEqual(self.ask("a.txt"), (200, b"%03d" % i))
                self.write("b.txt", b"x%02d" % i)
                os.rename(self.dir + "/b.txt", self.dir + "/a.txt")
                self.assertEqual(self.ask("a.txt"), (200, b"x%02d" % i))
                os.rename(self.dir + "/a.txt", self.dir + "/old.txt")  # aside, and another in its place
                self.assertEqual(self.ask("a.txt")[0], 404)
                self.write("a.txt", b"y%02d" % i)
                self.assertEqual(self.ask("a.txt"), (200, b"y%02d" % i))
        os.remove(self.dir + "/a.txt")
        self.assertEqual(self.ask("a.txt")[0], 404)

    def test_a_directory_exchanged_is_seen_within_a_second(self):
        for name in ("v1", "v2"):
            os.mkdir(self.dir + "/" + name)
            self.write(name + "/a.txt", name.encode())
        os.symlink("v1", self.dir + "/now")
        self.assertEqual(self.ask("now/a.txt"), (200, b"v1"))
        os.symlink("v2", self.dir + "/next")
        os.rename(self.dir + "/next", self.dir + "/now")
        time.sleep(1.1)
        self.assertEqual(self.ask("now/a.txt"), (200, b"v2"))

    def test_the_compressed_file_beside_it(self):
        self.write("a.txt", b"plain")
        gz = b"Accept-Encoding: gzip, br\r\n"
        self.assertEqual(self.ask("a.txt", gz), (200, b"plain"))
        self.write("a.txt.br", b"br")
        time.sleep(1.1)
        self.assertEqual(self.ask("a.txt", gz), (200, b"br"))
        self.assertEqual(self.ask("a.txt"), (200, b"plain"))
        os.remove(self.dir + "/a.txt.br")
        self.assertEqual(self.ask("a.txt", gz), (200, b"plain"))

    def test_more_files_than_are_kept(self):
        for i in range(600): self.write(f"{i}.txt", b"%d" % i)
        for _ in range(3):
            for i in range(600): self.assertEqual(self.ask(f"{i}.txt"), (200, b"%d" % i))
        self.assertLess(len(links()), 330)
        os.mkfifo(self.dir + "/pipe.txt")
        self.assertEqual([self.ask(n)[0] for n in ("pipe.txt", "none", "../c.pem", "..")], [404] * 4)


class Scarce(unittest.TestCase):
    def test_service_returns_after_running_out_of_descriptors(self):
        port = PORT + 3
        few = subprocess.Popen([BIN], env={**os.environ, "PORT": str(port), "TLS_PORT": "0"},
                               preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_NOFILE, (44, 44)))
        self.addCleanup(few.wait)
        self.addCleanup(few.terminate)
        time.sleep(0.5)
        crowd = [socket.create_connection(("127.0.0.1", port), timeout=5) for _ in range(80)]
        time.sleep(0.3)
        for s in crowd[:60]:
            s.close()
        for s in crowd[60:]:
            self.assertTrue(talk(s, post(b"at last"), 1) == [(200, b"at last")])
            s.close()


if __name__ == "__main__":
    unittest.main()
