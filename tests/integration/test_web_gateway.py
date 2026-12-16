"""Check the web gateway: static files, origin check and WebSocket <-> TCP relay."""
import base64
import contextlib
import os
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

build = Path(sys.argv[1]).resolve()


def free_port():
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        return reserve.getsockname()[1]


def wait_for(port, process):
    for _ in range(200):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=1).close()
            return
        except ConnectionRefusedError:
            assert process.poll() is None, "process exited early"
            time.sleep(.02)
    raise RuntimeError("port %d did not open" % port)


def http_get(port, path, headers=""):
    with socket.create_connection(("127.0.0.1", port), timeout=10) as conn:
        conn.sendall(("GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\n%s\r\n" % (path, port, headers)).encode())
        data = b""
        while True:
            chunk = conn.recv(65536)
            if not chunk:
                return data
            data += chunk


class Browser:
    """Minimal WebSocket client that sends masked text frames like a browser."""

    def __init__(self, port, origin=None):
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=20)
        key = base64.b64encode(os.urandom(16)).decode()
        origin = origin or "http://127.0.0.1:%d" % port
        self.socket.sendall((
            "GET /ws HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nUpgrade: websocket\r\n"
            "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n"
            "Origin: %s\r\n\r\n" % (port, key, origin)).encode())
        head = b""
        while b"\r\n\r\n" not in head:
            chunk = self.socket.recv(1)
            if not chunk:
                break
            head += chunk
        self.status = head.split(b"\r\n", 1)[0].decode()

    def send(self, text, opcode=1, fin=True):
        payload = text.encode()
        mask = os.urandom(4)
        header = bytes([(0x80 if fin else 0) | opcode])
        if len(payload) < 126:
            header += bytes([0x80 | len(payload)])
        else:
            header += bytes([0x80 | 126]) + struct.pack("!H", len(payload))
        body = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        self.socket.sendall(header + mask + body)

    def _exact(self, count):
        data = b""
        while len(data) < count:
            chunk = self.socket.recv(count - len(data))
            if not chunk:
                raise EOFError
            data += chunk
        return data

    def read(self):
        """Return the next text message, skipping scoreboard lines."""
        while True:
            first, second = self._exact(2)
            length = second & 0x7F
            if length == 126:
                (length,) = struct.unpack("!H", self._exact(2))
            payload = self._exact(length)
            if first & 0x0F == 0x8:
                return None
            text = payload.decode()
            if not text.startswith(("SCOREBOARD_", "SCORE|")):
                return text

    def expect(self, text):
        actual = self.read()
        assert actual == text, (text, actual)

    def close(self):
        self.socket.close()


with tempfile.TemporaryDirectory() as directory, contextlib.ExitStack() as stack:
    shutil.copyfile("data/questions.txt", Path(directory) / "questions.txt")
    game_port, web_port = free_port(), free_port()
    server = subprocess.Popen([str(build / "server"), "-p", str(game_port), "-d", directory])
    stack.callback(server.wait)
    stack.callback(server.terminate)
    gateway = subprocess.Popen([sys.executable, "web/gateway.py", "--port", str(web_port),
                                "--server-port", str(game_port)], stdout=subprocess.DEVNULL)
    stack.callback(gateway.wait)
    stack.callback(gateway.terminate)
    wait_for(game_port, server)
    wait_for(web_port, gateway)

    page = http_get(web_port, "/")
    assert page.startswith(b"HTTP/1.1 200"), page[:40]
    assert "Đấu trường tri thức".encode() in page
    for path in ("/app.js", "/style.css", "/favicon.svg"):
        assert http_get(web_port, path).startswith(b"HTTP/1.1 200"), path
    for path in ("/../Makefile", "/gateway.py", "/static/app.js"):
        assert http_get(web_port, path).startswith(b"HTTP/1.1 404"), path

    foreign = Browser(web_port, origin="http://evil.example")
    assert foreign.status.endswith("403 Forbidden"), foreign.status
    foreign.close()

    a, b = Browser(web_port), Browser(web_port)
    stack.callback(a.close)
    stack.callback(b.close)
    for peer in (a, b):
        assert peer.status.endswith("101 Switching Protocols"), peer.status
        peer.expect("GATEWAY|CONNECTED")
    a.send("PING")
    a.expect("PONG")
    a.send("PING\nPING")
    a.expect("GATEWAY|BAD_MESSAGE")
    a.send("PI", fin=False)  # a message split into two WebSocket frames
    a.send("NG", opcode=0)
    a.expect("PONG")

    for peer, name in ((a, "weban"), (b, "webtu")):
        peer.send("REGISTER|%s|secret" % name)
        peer.expect("200|OK")
        peer.send("LOGIN|%s|secret" % name)
        peer.expect("200|OK")
    a.send("JOIN")
    a.expect("200|OK")
    a.expect("PLAYERS|1|weban")
    b.send("JOIN")
    b.expect("200|OK")
    assert a.read().startswith("PLAYERS|2|")
    assert b.read().startswith("PLAYERS|2|")
    a.send("START")
    for peer in (a, b):
        question = peer.read()
        while not question.startswith("QUESTION|"):
            assert question == "200|OK" or question.startswith("PLAYERS|"), question
            question = peer.read()
        assert question.split("|")[2] == "QUALIFY", question
        assert len(question.split("|")) == 9, question

    b.close()
    a.send("LOGOUT")
    reply = a.read()
    while reply != "200|OK":
        assert not reply[:1].isdigit(), reply
        reply = a.read()
    gateway.terminate()
    gateway.wait(timeout=5)
    server.terminate()
    server.wait(timeout=5)
    unavailable = subprocess.Popen([sys.executable, "web/gateway.py", "--port", str(web_port),
                                    "--server-port", str(game_port)], stdout=subprocess.DEVNULL)
    stack.callback(unavailable.wait)
    stack.callback(unavailable.terminate)
    wait_for(web_port, unavailable)
    lonely = Browser(web_port)
    lonely.expect("GATEWAY|SERVER_UNAVAILABLE")
    assert lonely.read() is None
    lonely.close()

print("web gateway tests passed")
