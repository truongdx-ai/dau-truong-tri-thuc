#!/usr/bin/env python3
"""Cổng web cho Đấu trường tri thức.

Phục vụ giao diện trong web/static và chuyển mỗi kết nối WebSocket thành
một kết nối TCP tới server C. Mỗi dòng giao thức là một tin nhắn văn bản;
cổng không hiểu hay đổi nội dung, nên server vẫn là nơi kiểm tra mọi luật.
Chỉ dùng thư viện chuẩn của Python 3.8+.

    python3 web/gateway.py                      # http://127.0.0.1:8080
    python3 web/gateway.py --listen 0.0.0.0     # cho máy khác trong mạng LAN
"""
import argparse
import asyncio
import base64
import hashlib
import logging
import os
import struct
from pathlib import Path
from urllib.parse import urlsplit

STATIC_DIR = Path(__file__).resolve().parent / "static"
STATIC_FILES = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/index.html": ("index.html", "text/html; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
    "/style.css": ("style.css", "text/css; charset=utf-8"),
    "/favicon.svg": ("favicon.svg", "image/svg+xml"),
}
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
MAX_HEADER_BYTES = 8192
MAX_FRAME_BYTES = 4096
MAX_LINE_BYTES = 1023  # 1024 byte giới hạn giao thức, trừ ký tự LF

log = logging.getLogger("gateway")


class Closed(Exception):
    """Phía trình duyệt đã đóng WebSocket."""


def encode_frame(opcode, payload=b""):
    header = bytes([0x80 | opcode])
    length = len(payload)
    if length < 126:
        header += bytes([length])
    elif length < 1 << 16:
        header += bytes([126]) + struct.pack("!H", length)
    else:
        header += bytes([127]) + struct.pack("!Q", length)
    return header + payload


async def read_frame(reader):
    """Đọc một frame từ trình duyệt, trả về (fin, opcode, payload)."""
    first, second = await reader.readexactly(2)
    fin, opcode = bool(first & 0x80), first & 0x0F
    if not second & 0x80:
        raise Closed("client frame is not masked")
    length = second & 0x7F
    if length == 126:
        (length,) = struct.unpack("!H", await reader.readexactly(2))
    elif length == 127:
        (length,) = struct.unpack("!Q", await reader.readexactly(8))
    if length > MAX_FRAME_BYTES:
        raise Closed("frame too large")
    mask = await reader.readexactly(4)
    data = await reader.readexactly(length)
    return fin, opcode, bytes(b ^ mask[i % 4] for i, b in enumerate(data))


async def read_messages(reader, writer):
    """Sinh các tin nhắn văn bản hoàn chỉnh, tự trả lời ping và close."""
    parts = []
    while True:
        fin, opcode, payload = await read_frame(reader)
        if opcode == 0x8:
            writer.write(encode_frame(0x8, payload[:2]))
            raise Closed("close frame")
        if opcode == 0x9:
            writer.write(encode_frame(0xA, payload))
            continue
        if opcode == 0xA:
            continue
        if opcode not in (0x0, 0x1):
            raise Closed("unsupported opcode %d" % opcode)
        parts.append(payload)
        if sum(len(part) for part in parts) > MAX_FRAME_BYTES:
            raise Closed("message too large")
        if fin:
            yield b"".join(parts).decode("utf-8")
            parts = []


def send_text(writer, text):
    writer.write(encode_frame(0x1, text.encode("utf-8")))


async def browser_to_server(ws_reader, ws_writer, tcp_writer):
    async for message in read_messages(ws_reader, ws_writer):
        line = message.encode("utf-8")
        if b"\n" in line or b"\r" in line or len(line) > MAX_LINE_BYTES:
            send_text(ws_writer, "GATEWAY|BAD_MESSAGE")
            continue
        tcp_writer.write(line + b"\n")
        await tcp_writer.drain()


async def server_to_browser(tcp_reader, ws_writer):
    while True:
        line = await tcp_reader.readline()
        if not line:
            return
        send_text(ws_writer, line.rstrip(b"\r\n").decode("utf-8", "replace"))
        await ws_writer.drain()


async def relay(ws_reader, ws_writer, server_address):
    try:
        tcp_reader, tcp_writer = await asyncio.open_connection(*server_address)
    except OSError:
        send_text(ws_writer, "GATEWAY|SERVER_UNAVAILABLE")
        ws_writer.write(encode_frame(0x8, struct.pack("!H", 1011)))
        await ws_writer.drain()
        return
    send_text(ws_writer, "GATEWAY|CONNECTED")
    upstream = asyncio.ensure_future(browser_to_server(ws_reader, ws_writer, tcp_writer))
    downstream = asyncio.ensure_future(server_to_browser(tcp_reader, ws_writer))
    done, pending = await asyncio.wait(
        {upstream, downstream}, return_when=asyncio.FIRST_COMPLETED
    )
    for task in pending:
        task.cancel()
    for task in done:
        error = task.exception()
        if error is not None and not isinstance(error, (Closed, asyncio.IncompleteReadError,
                                                        ConnectionError)):
            log.warning("relay stopped: %r", error)
    if downstream in done:
        send_text(ws_writer, "GATEWAY|SERVER_CLOSED")
        ws_writer.write(encode_frame(0x8, struct.pack("!H", 1000)))
    tcp_writer.close()


def same_origin(headers):
    origin = headers.get("origin")
    if origin is None:
        return True
    return urlsplit(origin).netloc.lower() == headers.get("host", "").lower()


def http_response(status, body, content_type="text/plain; charset=utf-8"):
    head = (
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
        "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
        "Connection: close\r\n\r\n" % (status, content_type, len(body))
    )
    return head.encode("ascii") + body


async def read_request(reader):
    head = await reader.readuntil(b"\r\n\r\n")
    if len(head) > MAX_HEADER_BYTES:
        raise ValueError("header too large")
    lines = head.decode("latin-1").split("\r\n")
    method, target, _ = lines[0].split(" ", 2)
    headers = {}
    for line in lines[1:]:
        if ":" in line:
            name, value = line.split(":", 1)
            headers[name.strip().lower()] = value.strip()
    return method, urlsplit(target).path, headers


async def handle(reader, writer, server_address):
    try:
        method, path, headers = await read_request(reader)
    except (ValueError, asyncio.IncompleteReadError, asyncio.LimitOverrunError):
        writer.close()
        return
    try:
        if path == "/ws" and headers.get("upgrade", "").lower() == "websocket":
            key = headers.get("sec-websocket-key")
            if not key or not same_origin(headers):
                writer.write(http_response("403 Forbidden", b"Forbidden\n"))
                return
            accept = base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest())
            writer.write(
                b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                b"Connection: Upgrade\r\nSec-WebSocket-Accept: " + accept + b"\r\n\r\n"
            )
            await relay(reader, writer, server_address)
        elif method == "GET" and path in STATIC_FILES:
            name, content_type = STATIC_FILES[path]
            writer.write(http_response("200 OK", (STATIC_DIR / name).read_bytes(), content_type))
        else:
            writer.write(http_response("404 Not Found", b"Not found\n"))
        await writer.drain()
    except (ConnectionError, asyncio.IncompleteReadError):
        pass
    finally:
        writer.close()


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description="Web gateway for Dau truong tri thuc")
    parser.add_argument("--listen", default="127.0.0.1", help="địa chỉ web (mặc định 127.0.0.1)")
    parser.add_argument("--port", type=int, default=8080, help="cổng web (mặc định 8080)")
    parser.add_argument("--server-host", default="127.0.0.1", help="host của server C")
    parser.add_argument("--server-port", type=int, default=5500, help="cổng của server C")
    return parser.parse_args(argv)


async def main(argv=None):
    args = parse_args(argv)
    address = (args.server_host, args.server_port)
    server = await asyncio.start_server(
        lambda r, w: handle(r, w, address), args.listen, args.port, limit=MAX_HEADER_BYTES
    )
    shown = "127.0.0.1" if args.listen in ("0.0.0.0", "") else args.listen
    print("Giao dien web: http://%s:%d  (server game %s:%d)" % (shown, args.port, *address),
          flush=True)
    async with server:
        await server.serve_forever()


if __name__ == "__main__":
    logging.basicConfig(level=os.environ.get("GATEWAY_LOG", "WARNING"))
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
