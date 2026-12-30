"""Drives a built `live_h3.main` over QUIC: python3 tests/h3_test.py /path/to/live_h3

Needs aioquic (Debian and Ubuntu: python3-aioquic). ENGINE=epoll tests the epoll engine.
"""
import asyncio, os, signal, socket, ssl, subprocess, sys, tempfile, time, unittest
from aioquic.asyncio.client import connect
from aioquic.asyncio.protocol import QuicConnectionProtocol
from aioquic.h3.connection import H3_ALPN, FrameType, H3Connection, encode_frame
from aioquic.h3.events import DataReceived, HeadersReceived
from aioquic.quic.configuration import QuicConfiguration
from aioquic.quic.events import ConnectionTerminated, StreamReset

BIN = os.path.abspath(sys.argv.pop(1))
PORT = int(os.environ.get("PORT", 18290))
UDP = PORT + 1


def start(workers=1):
    proc = subprocess.Popen([BIN], env={**os.environ, "PORT": str(PORT), "TLS_PORT": str(UDP), "WORKERS": str(workers),
                                        "CERT": tmp.name + "/c.pem", "KEY": tmp.name + "/k.pem"})
    for _ in range(100):
        try:
            socket.create_connection(("127.0.0.1", PORT)).close()
            return proc
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("server did not start")


def setUpModule():
    global server, tmp
    tmp = tempfile.TemporaryDirectory()
    subprocess.run(["openssl", "req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
                    "-subj", "/CN=localhost", "-days", "2", "-out", tmp.name + "/c.pem", "-keyout", tmp.name + "/k.pem"],
                   check=True, capture_output=True)
    server = start()


def tearDownModule():
    server.send_signal(signal.SIGTERM)
    server.wait(10)
    tmp.cleanup()


class Client(QuicConnectionProtocol):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.http = H3Connection(self._quic)
        self.got, self.done, self.ended, self.first = {}, {}, None, {}

    def send(self, method, path, body=b"", headers=(), end=True):
        id = self._quic.get_next_available_stream_id()
        self.got[id] = [{}, b"", None]
        self.done[id] = asyncio.get_running_loop().create_future()
        self.first[id] = asyncio.get_running_loop().create_future()
        self.http.send_headers(id, [(b":method", method.encode()), (b":scheme", b"https"), (b":authority", b"localhost"),
                                    (b":path", path.encode()), *headers], end_stream=end and not body)
        if body: self.http.send_data(id, body, end_stream=end)
        self.transmit()
        return id

    async def ask(self, *args, timeout=15, **kwargs):
        id = self.send(*args, **kwargs)
        await asyncio.wait_for(self.done[id], timeout)
        head, body, _ = self.got[id]
        return int(head[b":status"]), body, head

    async def raw(self, fields):
        """A request aioquic itself would not write."""
        def text(top, bits, b):
            most = (1 << bits) - 1
            if len(b) < most: return bytes([top | len(b)]) + b
            out, left = bytes([top | most]), len(b) - most
            while left >= 128: out, left = out + bytes([left & 127 | 128]), left >> 7
            return out + bytes([left]) + b
        id = self._quic.get_next_available_stream_id()
        self.got[id] = [{}, b"", None]
        self.done[id], self.first[id] = (asyncio.get_running_loop().create_future() for _ in range(2))
        head = bytes(2) + b"".join(text(0x20, 3, n) + text(0, 7, v) for n, v in fields)
        self._quic.send_stream_data(id, encode_frame(FrameType.HEADERS, head), True)
        self.http._get_or_create_stream(id)
        self.transmit()
        await asyncio.wait_for(self.done[id], 5)
        return id

    def quic_event_received(self, event):
        if isinstance(event, StreamReset) and event.stream_id in self.done:
            self.got[event.stream_id][2] = event.error_code
            if not self.done[event.stream_id].done(): self.done[event.stream_id].set_result(None)
        if isinstance(event, ConnectionTerminated):
            self.ended = event
            for f in self.done.values():
                if not f.done(): f.set_exception(ConnectionError(event.reason_phrase))
        for e in self.http.handle_event(event):
            if e.stream_id not in self.got: continue
            if isinstance(e, HeadersReceived): self.got[e.stream_id][0].update(e.headers)
            if isinstance(e, DataReceived): self.got[e.stream_id][1] += e.data
            if not self.first[e.stream_id].done(): self.first[e.stream_id].set_result(None)
            if e.stream_ended and not self.done[e.stream_id].done(): self.done[e.stream_id].set_result(None)


def client(**more):
    c = QuicConfiguration(is_client=True, alpn_protocols=more.pop("alpn", H3_ALPN), verify_mode=ssl.CERT_NONE, **more)
    return connect("127.0.0.1", UDP, configuration=c, create_protocol=Client)


def resident_kb():
    out = subprocess.run(["pgrep", "-P", str(server.pid)], capture_output=True, text=True).stdout.split()
    return sum(int(l.split()[1]) for p in out for l in open(f"/proc/{p}/status") if l.startswith("VmRSS"))


class Http3(unittest.IsolatedAsyncioTestCase):
    async def test_the_same_handlers(self):
        async with client() as c:
            status, body, head = await c.ask("GET", "/sum?a=13&b=42")
            self.assertEqual((status, body, head[b"content-length"], head[b"content-type"]), (200, b"55", b"2", b"text/plain"))
            self.assertIn(b"date", head)
            status, body, head = await c.ask("GET", "/heads/a%20b", headers=[(b"x-a", b"1"), (b"cookie", b"a=1"), (b"cookie", b"b=2")])
            self.assertEqual((status, body, head[b"x-mixed-case"]), (207, b"/heads/a%20b localhost 1 2", b"Yes"))
            self.assertEqual((await c.ask("GET", "/nowhere"))[0], 404)
            status, _, head = await c.ask("DELETE", "/sum")
            self.assertEqual((status, head[b"allow"]), (405, b"GET, HEAD"))
            # aioquic does not know that an answer to HEAD has a length and no body, so one without a length.
            status, body, _ = await c.ask("HEAD", "/count/4")
            self.assertEqual((status, body), (200, b""))
            self.assertEqual((await c.ask("GET", "/static/hello.txt"))[0], 200)
            self.assertEqual((await c.ask("GET", "/ws"))[0], 501)

    async def test_bodies_of_all_sizes_go_there_and_back(self):
        async with client() as c:
            for n in (0, 1, 1200, 70_000, 1_048_576):
                want = os.urandom(n)
                self.assertEqual((await c.ask("POST", "/echo", want))[:2], (200, want))
            # In pieces, without a length.
            id = c.send("POST", "/echo", b"one ", end=False)
            await asyncio.sleep(0.05)
            c.http.send_data(id, b"two", end_stream=True); c.transmit()
            await asyncio.wait_for(c.done[id], 5)
            self.assertEqual(c.got[id][1], b"one two")
            self.assertEqual((await c.ask("POST", "/echo", b"x" * 1_048_577))[0], 413)
            # The answer does not wait for the end of a body that is too large already.
            id = c.send("POST", "/echo", b"x" * 1_200_000, end=False)
            await asyncio.wait_for(c.done[id], 1.5)
            self.assertEqual(c.got[id][0][b":status"], b"413")
            self.assertEqual((await c.ask("GET", "/sum?a=1"))[1], b"1")

    async def test_a_large_answer(self):
        async with client() as c:
            status, body, _ = await c.ask("GET", "/big/20000000", timeout=60)
            self.assertEqual((status, len(body), body.strip(b"x")), (200, 20_000_000, b""))

    async def test_many_streams_and_many_connections(self):
        async def one(n):
            async with client() as c:
                got = await asyncio.gather(*(c.ask("GET", f"/sum?a={n}&b={i}") for i in range(100)))
                self.assertEqual([g[1] for g in got], [str(n + i).encode() for i in range(100)])
                # More than may be open at once, one after another.
                for i in range(150): self.assertEqual((await c.ask("GET", f"/sum?a={i}"))[1], str(i).encode())
        await asyncio.gather(*(one(n) for n in range(10)))

    async def test_waits_do_not_hold_up_the_others(self):
        async with client() as c:
            began = time.monotonic()
            slow = [asyncio.ensure_future(c.ask("POST", "/wait/500", b"%d" % i)) for i in range(50)]
            await asyncio.sleep(0.05)
            self.assertEqual((await c.ask("GET", "/sum?a=7"))[1], b"7")
            self.assertLess(time.monotonic() - began, 0.4)
            self.assertEqual([(await s)[1] for s in slow], [b"%d" % i for i in range(50)])
            self.assertLess(time.monotonic() - began, 1.5)
            self.assertEqual((await c.ask("POST", "/task", b"to a helper"))[1], b"to a helper")

    async def test_events_come_one_by_one(self):
        async with client() as c:
            status, body, head = await c.ask("GET", "/count/4")
            self.assertEqual((status, head[b"content-type"]), (200, b"text/event-stream"))
            self.assertEqual(body, b"".join(b"event: tick\ndata: %d\n\n" % i for i in range(1, 5)))
            self.assertNotIn(b"content-length", head)

    async def test_a_client_that_leaves_ends_the_flood(self):
        for _ in range(3):
            async with client() as c:
                id = c.send("GET", "/flood")
                await asyncio.wait_for(c.first[id], 5)
                c._quic.stop_stream(id, 0x10c); c.transmit()
                await asyncio.sleep(0.1)
                self.assertEqual((await c.ask("GET", "/sum?a=2"))[1], b"2")
        # And one that goes without a word.
        async with client() as c:
            id = c.send("GET", "/flood")
            await asyncio.wait_for(c.first[id], 5)
            c._transport.abort()
        async with client() as c: self.assertEqual((await c.ask("GET", "/sum?a=2"))[1], b"2")

    async def test_requests_taken_back(self):
        async with client() as c:
            for _ in range(20):
                ids = [c.send("POST", "/wait/50", b"x") for _ in range(20)]
                for id in ids: c._quic.reset_stream(id, 0x10c); c._quic.stop_stream(id, 0x10c)
                c.transmit()
                await asyncio.sleep(0.02)
            await asyncio.sleep(0.2)
            self.assertEqual((await c.ask("GET", "/sum?a=3"))[1], b"3")

    async def test_requests_that_are_none(self):
        base = [(b":method", b"GET"), (b":scheme", b"https"), (b":authority", b"localhost")]
        for head in (base, base + [(b":path", b"/a b")], base + [(b":path", b"/\r\nX: y")], base + [(b":path", b"/sum"), (b"Upper", b"x")],
                     base + [(b":path", b"/sum"), (b"connection", b"close")], base + [(b":path", b"/sum"), (b"x", b"a\r\nb: c")]):
            async with client() as c:
                try:
                    id = await c.raw(head)
                    # A field with a line's end in it may also be left out, or lose it.
                    want = (b"400", b"200") if head[-1][0] == b"x" else (b"400",)
                    self.assertTrue(c.got[id][2] is not None or c.got[id][0].get(b":status") in want, (head, c.got[id]))
                except ConnectionError: pass
        async with client() as c: self.assertEqual((await c.ask("GET", "/sum?a=2"))[1], b"2")

    async def test_a_large_head_is_refused(self):
        async with client() as c:
            head = [(b"x-%d" % i, b"y" * 500) for i in range(200)]
            id = await c.raw([(b":method", b"GET"), (b":scheme", b"https"), (b":authority", b"a"), (b":path", b"/sum"), *head])
            self.assertEqual(c.got[id][0].get(b":status"), b"431")

    async def test_a_request_that_never_ends(self):
        async with client() as c:
            id = c.send("POST", "/echo", b"x", end=False)
            await asyncio.wait_for(c.done[id], 6)
            self.assertIsNotNone(c.got[id][2])

    async def test_a_client_that_speaks_something_else(self):
        with self.assertRaises(ConnectionError):
            async with client(alpn=["hq-interop"]) as c: await c.ask("GET", "/")

    async def test_an_idle_connection_is_closed(self):
        async with client() as c:
            await c.ask("GET", "/sum")
            for _ in range(80):
                if c.ended: break
                await asyncio.sleep(0.1)
            self.assertIsNotNone(c.ended)

    async def test_noise(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("127.0.0.1", UDP))
        for i in range(3000):
            try: s.send(os.urandom(1 + i % 1400))
            except OSError: pass
        # What came back for it would leave no room for the answer.
        s.settimeout(0.5)
        try:
            while True: s.recv(2000)
        except TimeoutError: pass
        # A version nobody has is answered with ours.
        s.settimeout(3)
        s.send(b"\xc0\x1a\x2a\x3a\x4a\x08" + b"d" * 8 + b"\x08" + b"s" * 8 + bytes(1200))
        while True:
            got = s.recv(2000)
            if got[1:5] == bytes(4): break
        self.assertIn(b"\0\0\0\1", got[5:])
        s.close()
        async with client() as c: self.assertEqual((await c.ask("GET", "/sum?a=2"))[1], b"2")

    async def test_unfinished_handshakes_and_then_a_client(self):
        # Each a first packet of its own and no more: past some number, a client has to answer a Retry.
        from aioquic.quic.connection import QuicConnection
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        for _ in range(600):
            q = QuicConnection(configuration=QuicConfiguration(is_client=True, alpn_protocols=H3_ALPN, verify_mode=ssl.CERT_NONE))
            q.connect(("127.0.0.1", UDP), now=time.time())
            for data, _ in q.datagrams_to_send(now=time.time()): s.sendto(data, ("127.0.0.1", UDP))
        s.close()
        async with client() as c:
            self.assertEqual((await c.ask("GET", "/sum?a=2"))[1], b"2")
            self.assertTrue(c._quic._retry_source_connection_id is not None)

    async def test_a_handler_that_traps(self):
        async with client() as c:
            with self.assertRaises((ConnectionError, asyncio.TimeoutError)): await c.ask("GET", "/trap", timeout=2)
        await asyncio.sleep(0.5)
        async with client() as c: self.assertEqual((await c.ask("GET", "/sum?a=2"))[1], b"2")

    async def test_memory_stays_where_it_is(self):
        async def round():
            async with client() as c:
                await asyncio.gather(*(c.ask("POST", "/echo", bytes(50_000)) for _ in range(20)))
        for _ in range(10): await round()
        before = resident_kb()
        for _ in range(60): await round()
        self.assertLess(resident_kb() - before, 8_000)


if __name__ == "__main__":
    unittest.main(verbosity=2)
