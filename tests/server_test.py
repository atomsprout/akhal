"""Drives a built `live.main` over real sockets: python3 tests/server_test.py /path/to/live"""
import io, os, select, signal, socket, ssl, subprocess, sys, tempfile, time, unittest

BIN = os.path.abspath(sys.argv.pop(1))
PORT, TLS_PORT = 18190, 18191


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


if __name__ == "__main__":
    unittest.main()
