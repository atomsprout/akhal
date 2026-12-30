"""Runs each example for real and talks to it, one after another: `python3 tests/examples_test.py DIR`,
where DIR holds the binaries `hello`, `notes`, `login`, `upload` and `events`. All of them listen on 8080."""
import http.client, json, os, signal, subprocess, sys, tempfile, time, unittest

BINARIES = os.path.abspath(sys.argv.pop(1)) if len(sys.argv) > 1 else "."


class Example(unittest.TestCase):
    name = None

    def setUp(self):
        if not self.name: self.skipTest("the base class")
        self.dir = tempfile.TemporaryDirectory()
        env = dict(os.environ, SECRET="0123456789abcdef" * 4)
        self.server = subprocess.Popen([os.path.join(BINARIES, self.name)], cwd=self.dir.name, env=env)
        self.addCleanup(self.stop)
        for _ in range(100):
            try: self.ask("GET", "/"); return
            except OSError: time.sleep(0.05)
        self.fail(f"{self.name} does not answer")

    def stop(self):
        self.server.send_signal(signal.SIGTERM)
        self.server.wait(10)
        self.dir.cleanup()

    def ask(self, method, path, body=None, headers={}):
        c = http.client.HTTPConnection("127.0.0.1", 8080, timeout=10)
        try:
            c.request(method, path, body, headers)
            r = c.getresponse()
            return r.status, r.read(), r.headers
        finally: c.close()


class Hello(Example):
    name = "hello"

    def test_it(self):
        self.assertEqual(self.ask("GET", "/hello/ada")[:2], (200, b"hello ada\n"))
        self.assertEqual(self.ask("GET", "/api/notes")[0], 401)
        key = {"X-Api-Key": "secret"}
        self.assertEqual(self.ask("POST", "/api/notes", '{"text":"hay"}', key)[0], 201)


class Notes(Example):
    name = "notes"

    def test_it(self):
        s, b, _ = self.ask("POST", "/notes", '{"text":"it\'s hay"}')
        self.assertEqual((s, json.loads(b)), (201, {"id": 1, "text": "it's hay"}))
        self.assertEqual(self.ask("PUT", "/notes/1", '{"text":"oats"}')[0], 200)
        # Every worker sees it, whichever takes the connection.
        for _ in range(20):
            self.assertEqual(json.loads(self.ask("GET", "/notes")[1]), [{"id": 1, "text": "oats"}])
        self.assertEqual(self.ask("DELETE", "/notes/1")[0], 200)
        self.assertEqual(self.ask("GET", "/notes/1")[0], 404)
        self.assertEqual(self.ask("POST", "/notes", '{"text":""}')[0], 422)


class Login(Example):
    name = "login"

    def test_it(self):
        self.assertEqual(self.ask("GET", "/me")[0], 401)
        bad = self.ask("POST", "/login", '{"name":"ada","password":"no"}')
        self.assertEqual(bad[0], 401)
        s, _, h = self.ask("POST", "/login", '{"name":"ada","password":"correct horse"}')
        self.assertEqual(s, 200)
        cookie = h["Set-Cookie"].split(";")[0]
        self.assertEqual(self.ask("GET", "/me", headers={"Cookie": cookie})[:2], (200, b"you are ada\n"))
        self.assertEqual(self.ask("GET", "/me", headers={"Cookie": cookie[:-2] + "AA"})[0], 401)


class Upload(Example):
    name = "upload"

    def form(self, file, data):
        return (b'--B\r\nContent-Disposition: form-data; name="file"; filename="' + file + b'"\r\n\r\n' + data
                + b'\r\n--B--\r\n'), {"Content-Type": "multipart/form-data; boundary=B"}

    def test_it(self):
        data = os.urandom(3_000_000)
        s, _, h = self.ask("POST", "/files", *self.form(b"../../photo.JPG", data))
        self.assertEqual(s, 201)
        s, got, head = self.ask("GET", h["Location"])
        self.assertEqual((s, got == data, head["X-Content-Type-Options"]), (200, True, "nosniff"))
        self.assertEqual(self.ask("POST", "/files", *self.form(b"x.html", b"<script>"))[0], 415)


class Events(Example):
    name = "events"

    def test_it(self):
        self.assertEqual(self.ask("GET", "/story?words=3")[1], b"word 0, word 1, word 2, the end.\n")
        self.assertEqual(self.ask("GET", "/fetch?url=http://127.0.0.1:8080/")[0], 403)
        c = http.client.HTTPConnection("127.0.0.1", 8080, timeout=10)
        c.request("GET", "/clock")
        r = c.getresponse()
        self.assertEqual(r.headers["Content-Type"], "text/event-stream")
        seen = [r.readline() for _ in range(6)]
        self.assertEqual([seen[0], seen[2], seen[3]], [b"event: tick\n", b"\n", b"event: tick\n"])
        c.close()


if __name__ == "__main__": unittest.main(verbosity=2)
