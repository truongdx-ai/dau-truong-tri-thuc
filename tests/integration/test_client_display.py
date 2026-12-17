"""Verify the actual CLI shows a countdown and a final scoreboard."""
from pathlib import Path
import os
import pty
import select
import socket
import subprocess
import sys
import time

build = Path(sys.argv[1]).resolve()
with socket.socket() as listener:
    listener.bind(("127.0.0.1", 0))
    listener.listen()
    listener.settimeout(5)
    master, slave = pty.openpty()
    client = subprocess.Popen([str(build / "client"), "-p", str(listener.getsockname()[1])],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=slave)
    os.close(slave)
    try:
        with listener.accept()[0] as peer:
            peer.sendall(b"QUESTION|7|TURN|2|Q|1|2|3|4\n")
            countdown = b""
            deadline = time.monotonic() + 5
            while b"Con lai 0 giay" not in countdown and time.monotonic() < deadline:
                if select.select([master], [], [], .2)[0]:
                    countdown += os.read(master, 4096)
            assert b"Con lai 2 giay (qid 7)" in countdown, countdown
            assert b"Con lai 1 giay (qid 7)" in countdown, countdown
            assert b"Con lai 0 giay (qid 7)" in countdown, countdown
            peer.sendall(b"TURN_RESULT|A|SKIPPED|5\nSCOREBOARD_BEGIN|7\n"
                         b"SCORE|an|5|ACTIVE\nSCORE|tu|15|ACTIVE\n"
                         b"SCOREBOARD_END|7\nGAME_OVER|WINNER|tu|15\n")
            peer.shutdown(socket.SHUT_WR)
            assert client.wait(timeout=5) == 0
            rendered = client.stdout.read()
            assert b"Bang diem (qid 7)" in rendered
            assert b"SKIPPED" in rendered
            assert b"Ket thuc van. Nguoi thang: tu, diem: 15" in rendered
            print("CLI countdown, scoreboard and final result rendered successfully")
    finally:
        if client.poll() is None:
            client.terminate()
            client.wait(timeout=5)
        client.stdin.close()
        client.stdout.close()
        os.close(master)

for raw in (False, True):
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(5)
        args = [str(build / "client"), "-p", str(listener.getsockname()[1])]
        if raw:
            args.append("-r")
        client = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE)
        try:
            with listener.accept()[0] as peer:
                peer.settimeout(5)
                shown = bytearray()

                def see(expected):
                    while True:
                        line = client.stdout.readline()
                        assert line, ("Client closed before rendering", expected)
                        shown.extend(line)
                        if expected in line:
                            return

                with peer.makefile("rb") as stream:
                    peer.sendall(b"QUESTION|7|TURN|30|Q|1|2|3|4\n")
                    see(b"QUESTION|7|TURN|30|Q|1|2|3|4" if raw else b"Cau hoi 7 (TURN, 30 giay)")
                    client.stdin.write(b" skip \n")
                    client.stdin.flush()
                    assert stream.readline() == b"SKIP|7\n"
                    peer.sendall(b"403|NOT_MAIN\n")
                    see(b"403|NOT_MAIN")
                    client.stdin.write(b" b \n")
                    client.stdin.flush()
                    assert stream.readline() == b"ANSWER|7|B\n"
                    client.stdin.write(b"d\nPING\n")
                    client.stdin.flush()
                    assert stream.readline() == b"PING\n"
                    peer.sendall(b"PONG\nROLE|SUB|an\n")
                peer.shutdown(socket.SHUT_WR)
            assert client.wait(timeout=5) == 0
            rendered = bytes(shown) + client.stdout.read()
            assert b"QUESTION|7|TURN|30|Q|1|2|3|4\n" in rendered
            if raw:
                assert b"Cau hoi 7" not in rendered
                assert b"Ban la nguoi choi phu" not in rendered
            else:
                assert b"Cau hoi 7 (TURN, 30 giay)" in rendered
                assert b"Ban la nguoi choi phu. Nguoi choi chinh: an." in rendered
        finally:
            if client.poll() is None:
                client.terminate()
                client.wait(timeout=5)
            client.stdin.close()
            client.stdout.close()
            client.stderr.close()
print("CLI shortcuts and raw mode passed")
