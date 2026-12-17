"""Đo độ trễ PING của một client trong lúc server đang bận (ví dụ chạy song song
với `loadtest -m join`). Gửi PING mỗi 50 ms trong N giây, in p50/p95/max.

    python3 tests/load/ping_probe.py 5600 20
"""
import socket
import statistics
import sys
import time

port = int(sys.argv[1])
duration = float(sys.argv[2]) if len(sys.argv) > 2 else 20.0
samples = []
with socket.create_connection(("127.0.0.1", port), timeout=60) as conn:
    reader = conn.makefile("rb")
    deadline = time.monotonic() + duration
    while time.monotonic() < deadline:
        started = time.monotonic()
        conn.sendall(b"PING\n")
        assert reader.readline() == b"PONG\n"
        samples.append((time.monotonic() - started) * 1000)
        time.sleep(0.05)
samples.sort()
print("probe pings=%d p50=%.2f ms p95=%.2f ms max=%.2f ms" % (
    len(samples), statistics.median(samples), samples[int(len(samples) * 0.95) - 1], samples[-1]))
