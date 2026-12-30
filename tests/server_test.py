"""Drives a built `live.main` over real sockets: python3 tests/server_test.py /path/to/live

ENGINE=epoll tests the epoll engine; without it the server must be on io_uring. PORT moves both ports.
"""
import io, os, resource, select, signal, socket, ssl, subprocess, sys, tempfile, time, unittest

BIN = os.path.abspath(sys.argv.pop(1))
PORT = int(os.environ.get("PORT", 18190))
TLS_PORT = PORT + 1
ENGINE = os.environ.get("ENGINE", "io_uring")


def setUpModule():
    global proc, tmp
    tmp = tempfile.TemporaryDirectory()
    cert, key = tmp.name + "/c.pem", tmp.name + "/k.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
                    "-subj", "/CN=localhost", "-days", "2", "-out", cert, "-keyout", key], check=True, capture_output=True)
    proc = subprocess.Popen([BIN], env={**os.environ, "PORT": str(PORT), "TLS_PORT": str(TLS_PORT), "CERT": cert, "KEY": key})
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


def worker():
    with open(f"/proc/{proc.pid}/task/{proc.pid}/children") as f:
        return f.read().strip()


def links():
    folder = f"/proc/{worker()}/fd"
    return [os.readlink(f"{folder}/{fd}") for fd in os.listdir(folder)]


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

    def test_idle_connections_rest_and_wake(self):
        # Idle for more than a second, a connection on io_uring waits in epoll; idle_ms is 4 s.
        s = self.connect()
        f = s.makefile("rb")
        for body in (b"first", b"after a rest", b"right after"):
            s.sendall(post(body))
            self.assertEqual(read_reply(f), (200, body))
            if body == b"first":
                time.sleep(2.5)

    def test_a_resting_client_that_hangs_up(self):
        s = self.connect()
        s.sendall(post(b"bye"))
        self.assertEqual(read_reply(s.makefile("rb")), (200, b"bye"))
        descriptors = lambda: len(os.listdir(f"/proc/{worker()}/fd"))
        before = descriptors()
        time.sleep(2.5)
        s.close()
        for _ in range(50):
            if descriptors() < before:
                break
            time.sleep(0.05)
        self.assertLess(descriptors(), before)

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


class Scarce(unittest.TestCase):
    def test_service_returns_after_running_out_of_descriptors(self):
        port = PORT + 2
        few = subprocess.Popen([BIN], env={**os.environ, "PORT": str(port), "TLS_PORT": "0"},
                               preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_NOFILE, (40, 40)))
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
