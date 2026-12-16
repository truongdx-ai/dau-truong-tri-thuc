#!/usr/bin/env python3
"""Reproducible load test suite (L1-L5) for Dau truong tri thuc server.

Scenarios:
  L1 - Concurrent PING throughput & latency at 10, 50, and 100 clients.
  L2 - Connection capacity storm: 100 active + 20 excess clients & slot reuse.
  L3 - Concurrent REGISTER/LOGIN burst exercising real 600k-iteration PBKDF2.
  L4 - 100-player concurrent lobby JOIN & chunked PLAYERS broadcast storm.
  L5 - 100-player game START, initial SCOREBOARD fan-out, and QUALIFY ANSWER burst.
"""
from __future__ import annotations

import argparse
import asyncio
from dataclasses import asdict, dataclass
import hashlib
import json
import math
import os
from pathlib import Path
import socket
import statistics
import subprocess
import sys
import tempfile
import time
from typing import Any


@dataclass
class ScenarioResult:
    id: str
    name: str
    concurrency: int
    requests: int
    errors: int
    error_rate_pct: float
    elapsed_s: float
    req_per_sec: float
    avg_ms: float
    p50_ms: float
    p95_ms: float
    p99_ms: float
    max_ms: float
    passed: bool
    notes: str = ""


def percentile(values: list[float], pct: float) -> float:
    if not values:
        return 0.0
    ordered = sorted(values)
    index = max(0, min(len(ordered) - 1, math.ceil(len(ordered) * pct / 100.0) - 1))
    return ordered[index]


def summarize(
    scenario_id: str,
    name: str,
    concurrency: int,
    latencies_ms: list[float],
    errors: int,
    elapsed_s: float,
    passed: bool,
    notes: str = "",
) -> ScenarioResult:
    total = len(latencies_ms) + errors
    error_rate = (errors / total * 100.0) if total else 0.0
    rps = (len(latencies_ms) / elapsed_s) if elapsed_s > 0 else 0.0
    avg_ms = statistics.fmean(latencies_ms) if latencies_ms else 0.0
    return ScenarioResult(
        id=scenario_id,
        name=name,
        concurrency=concurrency,
        requests=total,
        errors=errors,
        error_rate_pct=round(error_rate, 3),
        elapsed_s=round(elapsed_s, 3),
        req_per_sec=round(rps, 2),
        avg_ms=round(avg_ms, 3),
        p50_ms=round(percentile(latencies_ms, 50), 3),
        p95_ms=round(percentile(latencies_ms, 95), 3),
        p99_ms=round(percentile(latencies_ms, 99), 3),
        max_ms=round(max(latencies_ms) if latencies_ms else 0.0, 3),
        passed=passed,
        notes=notes,
    )


def reserve_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def seed_users(users_path: Path, count: int, iterations: int = 1000) -> None:
    """Create valid pbkdf2-sha256 records for fast 100-player gameplay load tests."""
    lines: list[str] = []
    password = b"loadpass"
    for i in range(count):
        salt = hashlib.sha256(f"salt-{i}".encode()).digest()[:16]
        digest = hashlib.pbkdf2_hmac("sha256", password, salt, iterations, dklen=32)
        lines.append(f"load_user_{i:03d}|pbkdf2-sha256|{iterations}|{salt.hex()}|{digest.hex()}\n")
    users_path.write_text("".join(lines), encoding="utf-8")


def write_questions(questions_path: Path, count: int = 30) -> None:
    lines = [
        f"Load question {i}: 2 + 2 = ?|1|2|3|4|D\n"
        for i in range(1, count + 1)
    ]
    questions_path.write_text("".join(lines), encoding="utf-8")


class ManagedServer:
    def __init__(self, server_bin: Path, preseed_users: int = 0):
        self.server_bin = server_bin
        self.preseed_users = preseed_users
        self.tmpdir: tempfile.TemporaryDirectory[str] | None = None
        self.proc: subprocess.Popen[bytes] | None = None
        self.port: int = 0

    async def __aenter__(self) -> ManagedServer:
        self.tmpdir = tempfile.TemporaryDirectory()
        data_dir = Path(self.tmpdir.name)
        write_questions(data_dir / "questions.txt")
        if self.preseed_users > 0:
            seed_users(data_dir / "users.db", self.preseed_users)
        self.port = reserve_port()
        self.proc = subprocess.Popen(
            [str(self.server_bin), "-p", str(self.port), "-d", str(data_dir)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        for _ in range(100):
            if self.proc.poll() is not None:
                err = self.proc.stderr.read().decode(errors="replace") if self.proc.stderr else ""
                raise RuntimeError(f"Server exited early: {err}")
            try:
                reader, writer = await asyncio.open_connection("127.0.0.1", self.port)
                writer.write(b"PING\n")
                await writer.drain()
                reply = await asyncio.wait_for(reader.readline(), timeout=2.0)
                writer.close()
                await writer.wait_closed()
                if reply == b"PONG\n":
                    return self
            except OSError:
                await asyncio.sleep(0.02)
        raise RuntimeError("Timed out waiting for server startup")

    async def __aexit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        if self.proc is not None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)
        if self.tmpdir is not None:
            self.tmpdir.cleanup()


class AsyncClient:
    """Async TCP client with background reader so broadcast buffers never stall."""

    def __init__(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
        self.reader = reader
        self.writer = writer
        self.responses: asyncio.Queue[str] = asyncio.Queue()
        self.events: asyncio.Queue[str] = asyncio.Queue()
        self.closed = False
        self.lines_read = 0
        self._task = asyncio.create_task(self._pump())

    @classmethod
    async def connect(cls, port: int, timeout: float = 5.0) -> AsyncClient:
        reader, writer = await asyncio.wait_for(
            asyncio.open_connection("127.0.0.1", port), timeout=timeout
        )
        return cls(reader, writer)

    async def _pump(self) -> None:
        try:
            while True:
                raw = await self.reader.readline()
                if not raw:
                    self.closed = True
                    await self.responses.put("")
                    await self.events.put("")
                    return
                self.lines_read += 1
                line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
                if line == "PONG" or (len(line) >= 4 and line[:3].isdigit() and line[3] == "|"):
                    await self.responses.put(line)
                else:
                    await self.events.put(line)
        except asyncio.CancelledError:
            raise
        except Exception:
            self.closed = True
            await self.responses.put("")
            await self.events.put("")

    async def command(self, line: str, timeout: float = 15.0) -> tuple[str, float]:
        t0 = time.perf_counter()
        self.writer.write((line + "\n").encode("utf-8"))
        await self.writer.drain()
        reply = await asyncio.wait_for(self.responses.get(), timeout=timeout)
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        if not reply:
            raise ConnectionError("Server closed connection")
        return reply, elapsed_ms

    async def wait_event(self, prefix: str, timeout: float = 15.0) -> str:
        deadline = time.perf_counter() + timeout
        while True:
            remaining = deadline - time.perf_counter()
            if remaining <= 0:
                raise TimeoutError(f"Timed out waiting for event {prefix}")
            event = await asyncio.wait_for(self.events.get(), timeout=remaining)
            if not event:
                raise ConnectionError(f"Connection closed while waiting for {prefix}")
            if event.startswith(prefix):
                return event

    async def close(self) -> None:
        self._task.cancel()
        try:
            await self._task
        except asyncio.CancelledError:
            pass
        self.writer.close()
        try:
            await self.writer.wait_closed()
        except OSError:
            pass


async def run_l1(server_bin: Path, levels: list[int], rounds: int) -> list[ScenarioResult]:
    results: list[ScenarioResult] = []
    for count in levels:
        async with ManagedServer(server_bin) as srv:
            clients = await asyncio.gather(*[AsyncClient.connect(srv.port) for _ in range(count)])
            latencies: list[float] = []
            errors = 0

            async def worker(client: AsyncClient) -> None:
                nonlocal errors
                for _ in range(rounds):
                    try:
                        reply, ms = await client.command("PING", timeout=10.0)
                        if reply == "PONG":
                            latencies.append(ms)
                        else:
                            errors += 1
                    except Exception:
                        errors += 1

            t0 = time.perf_counter()
            await asyncio.gather(*[worker(c) for c in clients])
            elapsed = time.perf_counter() - t0
            await asyncio.gather(*[c.close() for c in clients])
            results.append(
                summarize(
                    f"L1-{count}",
                    f"PING throughput ({count} clients x {rounds})",
                    count,
                    latencies,
                    errors,
                    elapsed,
                    passed=(errors == 0 and len(latencies) == count * rounds),
                )
            )
    return results


async def run_l2(server_bin: Path, excess: int = 20) -> ScenarioResult:
    async with ManagedServer(server_bin) as srv:
        latencies: list[float] = []
        errors = 0
        t0 = time.perf_counter()

        async def probe() -> tuple[AsyncClient | None, float | None]:
            try:
                client = await AsyncClient.connect(srv.port, timeout=5.0)
            except OSError:
                return None, None
            try:
                reply, ms = await client.command("PING", timeout=5.0)
                if reply == "PONG":
                    return client, ms
            except Exception:
                pass
            await client.close()
            return None, None

        probes = await asyncio.gather(*[probe() for _ in range(100 + excess)])
        accepted = [c for c, _ in probes if c is not None]
        rejected = len(probes) - len(accepted)
        latencies.extend(ms for _, ms in probes if ms is not None)

        # Free 20 slots and verify immediate reuse under concurrency.
        to_close = accepted[:excess]
        remaining = accepted[excess:]
        await asyncio.gather(*[c.close() for c in to_close])
        await asyncio.sleep(0.05)

        reused_probes = await asyncio.gather(*[probe() for _ in range(excess)])
        reused = [c for c, _ in reused_probes if c is not None]
        latencies.extend(ms for _, ms in reused_probes if ms is not None)
        elapsed = time.perf_counter() - t0

        await asyncio.gather(*[c.close() for c in remaining + reused])
        if len(accepted) != 100 or rejected != excess or len(reused) != excess:
            errors += abs(100 - len(accepted)) + abs(excess - rejected) + abs(excess - len(reused))
        passed = len(accepted) == 100 and rejected == excess and len(reused) == excess
        notes = f"accepted={len(accepted)}/100, rejected={rejected}/{excess}, reused={len(reused)}/{excess}"
        return summarize(
            "L2",
            "Capacity storm (100 active + 20 excess + reuse)",
            100 + excess,
            latencies,
            errors,
            elapsed,
            passed,
            notes,
        )


async def run_l3(server_bin: Path, auth_clients: int) -> ScenarioResult:
    async with ManagedServer(server_bin) as srv:
        clients = await asyncio.gather(*[AsyncClient.connect(srv.port) for _ in range(auth_clients)])
        latencies: list[float] = []
        errors = 0

        async def auth_flow(idx: int, client: AsyncClient) -> None:
            nonlocal errors
            user = f"auth_u{idx:03d}"
            for cmd in (f"REGISTER|{user}|secret123", f"LOGIN|{user}|secret123"):
                try:
                    reply, ms = await client.command(cmd, timeout=60.0)
                    if reply == "200|OK":
                        latencies.append(ms)
                    else:
                        errors += 1
                except Exception:
                    errors += 1

        t0 = time.perf_counter()
        await asyncio.gather(*[auth_flow(i, c) for i, c in enumerate(clients)])
        elapsed = time.perf_counter() - t0
        await asyncio.gather(*[c.close() for c in clients])
        return summarize(
            "L3",
            f"Concurrent REGISTER+LOGIN PBKDF2-600k ({auth_clients} clients)",
            auth_clients,
            latencies,
            errors,
            elapsed,
            passed=(errors == 0 and len(latencies) == auth_clients * 2),
            notes="Real 600k-iteration PBKDF2-HMAC-SHA256 on single-threaded poll server",
        )


async def run_l4_and_l5(server_bin: Path, players: int = 100) -> list[ScenarioResult]:
    async with ManagedServer(server_bin, preseed_users=players) as srv:
        clients = await asyncio.gather(*[AsyncClient.connect(srv.port) for _ in range(players)])

        # Authenticate all pre-seeded players first (isolated from L4/L5 measurements).
        async def login_one(i: int, client: AsyncClient) -> None:
            reply, _ = await client.command(f"LOGIN|load_user_{i:03d}|loadpass", timeout=30.0)
            if reply != "200|OK":
                raise RuntimeError(f"Pre-login failed for user {i}: {reply}")

        await asyncio.gather(*[login_one(i, c) for i, c in enumerate(clients)])

        # L4: 100 concurrent JOINs (triggers chunked PLAYERS_BEGIN/PART/END broadcasts).
        join_latencies: list[float] = []
        join_errors = 0

        async def join_one(client: AsyncClient) -> None:
            nonlocal join_errors
            try:
                reply, ms = await client.command("JOIN", timeout=20.0)
                if reply == "200|OK":
                    join_latencies.append(ms)
                else:
                    join_errors += 1
            except Exception:
                join_errors += 1

        t0 = time.perf_counter()
        # Host joins first so host slot is deterministic (index 0), then 99 join concurrently.
        await join_one(clients[0])
        await asyncio.gather(*[join_one(c) for c in clients[1:]])
        join_elapsed = time.perf_counter() - t0

        # Allow final broadcast lines to drain and ensure no client was dropped.
        await asyncio.sleep(0.1)
        alive_after_join = sum(1 for c in clients if not c.closed)
        total_lines_l4 = sum(c.lines_read for c in clients)
        l4_passed = join_errors == 0 and alive_after_join == players
        l4 = summarize(
            "L4",
            f"Lobby JOIN & broadcast storm ({players} players)",
            players,
            join_latencies,
            join_errors + (players - alive_after_join),
            join_elapsed,
            l4_passed,
            notes=f"alive={alive_after_join}/{players}, lines_delivered={total_lines_l4}",
        )

        # L5: Host starts game -> 100 receive QUESTION + SCOREBOARD -> 100 concurrent ANSWERs -> ROLE + TURN QUESTION.
        if not l4_passed:
            await asyncio.gather(*[c.close() for c in clients])
            l5 = summarize(
                "L5",
                f"Gameplay START + QUALIFY ANSWER burst ({players} players)",
                players,
                [],
                players,
                0.0,
                False,
                notes="Skipped because L4 dropped connections",
            )
            return [l4, l5]

        answer_latencies: list[float] = []
        answer_errors = 0
        t_game = time.perf_counter()

        start_reply, _ = await clients[0].command("START", timeout=20.0)
        if start_reply != "200|OK":
            raise RuntimeError(f"START failed: {start_reply}")

        qualify_questions = await asyncio.gather(
            *[c.wait_event("QUESTION|", timeout=20.0) for c in clients]
        )
        # Ensure all 100 clients also received the complete initial scoreboard (100 SCORE lines each).
        await asyncio.gather(*[c.wait_event("SCOREBOARD_END|", timeout=20.0) for c in clients])
        qid = qualify_questions[0].split("|")[1]

        async def answer_one(i: int, client: AsyncClient) -> None:
            nonlocal answer_errors
            choice = "D" if i % 2 == 0 else "A"
            try:
                reply, ms = await client.command(f"ANSWER|{qid}|{choice}", timeout=20.0)
                if reply == "200|RECEIVED":
                    answer_latencies.append(ms)
                else:
                    answer_errors += 1
            except Exception:
                answer_errors += 1

        await asyncio.gather(*[answer_one(i, c) for i, c in enumerate(clients)])

        roles = await asyncio.gather(*[c.wait_event("ROLE|", timeout=20.0) for c in clients])
        turn_questions = await asyncio.gather(
            *[c.wait_event("QUESTION|", timeout=20.0) for c in clients]
        )
        game_elapsed = time.perf_counter() - t_game

        main_count = sum(1 for r in roles if r == "ROLE|MAIN")
        sub_count = sum(1 for r in roles if r.startswith("ROLE|SUB|"))
        turn_count = sum(1 for q in turn_questions if "|TURN|" in q)
        alive_after_game = sum(1 for c in clients if not c.closed)

        await asyncio.gather(*[c.close() for c in clients])
        l5_passed = (
            answer_errors == 0
            and main_count == 1
            and sub_count == players - 1
            and turn_count == players
            and alive_after_game == players
        )
        l5 = summarize(
            "L5",
            f"Gameplay START + QUALIFY ANSWER burst ({players} players)",
            players,
            answer_latencies,
            answer_errors + (players - alive_after_game),
            game_elapsed,
            l5_passed,
            notes=f"MAIN={main_count}, SUB={sub_count}, TURN_Q={turn_count}/{players}",
        )
        return [l4, l5]


def format_markdown(results: list[ScenarioResult]) -> str:
    header = [
        "# Báo cáo Kiểm thử Chịu tải (Load Test L1–L5)",
        "",
        "| ID | Kịch bản | Concurrency | Requests | Errors (%) | Elapsed (s) | Req/s | Avg (ms) | p50 (ms) | p95 (ms) | p99 (ms) | Max (ms) | Kết quả |",
        "| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |",
    ]
    rows = []
    for r in results:
        status = "PASS" if r.passed else "FAIL"
        rows.append(
            f"| {r.id} | {r.name} | {r.concurrency} | {r.requests} | "
            f"{r.errors} ({r.error_rate_pct:.2f}%) | {r.elapsed_s:.3f} | {r.req_per_sec:.1f} | "
            f"{r.avg_ms:.2f} | {r.p50_ms:.2f} | {r.p95_ms:.2f} | {r.p99_ms:.2f} | {r.max_ms:.2f} | {status} |"
        )
    notes = ["", "## Ghi chú chi tiết"]
    for r in results:
        if r.notes:
            notes.append(f"- **{r.id}**: {r.notes}")
    return "\n".join(header + rows + notes) + "\n"


async def main_async(args: argparse.Namespace) -> int:
    server_bin = Path(args.build_dir).resolve() / "server"
    if not server_bin.exists():
        print(f"Server binary not found: {server_bin}", file=sys.stderr)
        return 2

    results: list[ScenarioResult] = []
    results.extend(await run_l1(server_bin, args.ping_levels, args.ping_rounds))
    results.append(await run_l2(server_bin, excess=20))
    results.append(await run_l3(server_bin, auth_clients=args.auth_clients))
    results.extend(await run_l4_and_l5(server_bin, players=args.players))

    markdown = format_markdown(results)
    print(markdown)

    if args.report_md:
        Path(args.report_md).parent.mkdir(parents=True, exist_ok=True)
        Path(args.report_md).write_text(markdown, encoding="utf-8")
    if args.report_json:
        Path(args.report_json).parent.mkdir(parents=True, exist_ok=True)
        Path(args.report_json).write_text(
            json.dumps([asdict(r) for r in results], indent=2, ensure_ascii=False) + "\n",
            encoding="utf-8",
        )

    return 0 if all(r.passed for r in results) else 1


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Run L1-L5 load tests against the server.")
    parser.add_argument("build_dir", nargs="?", default="build", help="Directory containing server binary")
    parser.add_argument(
        "--ping-levels",
        type=int,
        nargs="+",
        default=[10, 50, 100],
        help="Concurrent client counts for L1 PING throughput test",
    )
    parser.add_argument(
        "--ping-rounds",
        type=int,
        default=50,
        help="Number of PING requests per client in L1",
    )
    parser.add_argument(
        "--auth-clients",
        type=int,
        default=10,
        help="Concurrent clients for L3 real 600k-PBKDF2 REGISTER+LOGIN test",
    )
    parser.add_argument(
        "--players",
        type=int,
        default=100,
        help="Number of players for L4 lobby storm and L5 gameplay burst",
    )
    parser.add_argument("--report-md", help="Optional path to write Markdown summary report")
    parser.add_argument("--report-json", help="Optional path to write JSON metrics report")
    return parser.parse_args()


if __name__ == "__main__":
    sys.exit(asyncio.run(main_async(parse_args())))
