#!/usr/bin/env python3
"""QEMU QMP Snapshot & Fast-Reset Controller for deterministic-bus Co-Sim.

Allows booting a target-ISA QEMU guest (e.g. ARM64 qemu_cortex_a53 or custom
SoC machine) ONCE to Ready state, saving a VM snapshot (`savevm`), and then
restoring (`loadvm` / `system_reset`) per seed for 5x-10x higher fuzzing
throughput without re-running cold boot.

Stdlib-only Python 3. Run `--self-test` to verify QMP protocol handling offline.
"""

from __future__ import annotations

import argparse
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
from typing import Any


class QmpError(RuntimeError):
    """Raised when QEMU QMP returns an error response or disconnects."""


class QmpClient:
    """Minimal synchronous QEMU Machine Protocol (QMP) client over AF_UNIX."""

    def __init__(self, sock_path: str, timeout: float = 10.0) -> None:
        self.sock_path = sock_path
        self.timeout = timeout
        self._sock: socket.socket | None = None
        self._file = None
        self.events: list[dict[str, Any]] = []
        self.greeting: dict[str, Any] | None = None

    def connect(self, wait_timeout: float = 10.0) -> dict[str, Any]:
        deadline = time.monotonic() + wait_timeout
        last_err: OSError | None = None
        while time.monotonic() < deadline:
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            sock.settimeout(self.timeout)
            try:
                sock.connect(self.sock_path)
                self._sock = sock
                self._file = sock.makefile("rwb", buffering=0)
                break
            except OSError as exc:
                sock.close()
                last_err = exc
                time.sleep(0.02)
        if self._sock is None:
            raise QmpError(f"Timed out connecting to QMP socket {self.sock_path}: {last_err}")

        self.greeting = self._read_msg()
        if "QMP" not in self.greeting:
            raise QmpError(f"Unexpected QMP greeting: {self.greeting}")
        self.execute("qmp_capabilities")
        return self.greeting

    def close(self) -> None:
        if self._file is not None:
            try:
                self._file.close()
            except OSError:
                pass
            self._file = None
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None

    def _read_msg(self) -> dict[str, Any]:
        assert self._file is not None
        line = self._file.readline()
        if not line:
            raise QmpError("QMP connection closed unexpectedly")
        return json.loads(line.decode("utf-8"))

    def execute(self, cmd: str, arguments: dict[str, Any] | None = None) -> Any:
        assert self._file is not None
        payload: dict[str, Any] = {"execute": cmd}
        if arguments is not None:
            payload["arguments"] = arguments
        raw = (json.dumps(payload) + "\n").encode("utf-8")
        self._file.write(raw)

        while True:
            msg = self._read_msg()
            if "event" in msg:
                self.events.append(msg)
                continue
            if "error" in msg:
                err = msg["error"]
                raise QmpError(f"QMP '{cmd}' failed: {err.get('class')}: {err.get('desc')}")
            if "return" in msg:
                return msg["return"]
            raise QmpError(f"Unexpected QMP message: {msg}")

    def query_status(self) -> dict[str, Any]:
        return self.execute("query-status")

    def stop(self) -> None:
        self.execute("stop")

    def cont(self) -> None:
        self.execute("cont")

    def system_reset(self) -> None:
        self.execute("system_reset")

    def hmp(self, command_line: str) -> str:
        out = self.execute("human-monitor-command", {"command-line": command_line})
        return str(out or "")

    def savevm(self, tag: str) -> str:
        out = self.hmp(f"savevm {tag}")
        if "Error" in out or "error" in out.lower():
            raise QmpError(f"savevm {tag} failed: {out.strip()}")
        return out

    def loadvm(self, tag: str) -> str:
        out = self.hmp(f"loadvm {tag}")
        if "Error" in out or "error" in out.lower():
            raise QmpError(f"loadvm {tag} failed: {out.strip()}")
        return out

    def quit(self) -> None:
        try:
            self.execute("quit")
        except QmpError:
            pass


class QemuSnapshotSession:
    """Manages a persistent QEMU process with QMP snapshot/reset control."""

    def __init__(self, qemu_cmd: list[str], qmp_sock: str, startup_timeout: float = 15.0) -> None:
        self.qemu_cmd = list(qemu_cmd)
        self.qmp_sock = qmp_sock
        self.startup_timeout = startup_timeout
        self.proc: subprocess.Popen[bytes] | None = None
        self.qmp = QmpClient(qmp_sock, timeout=startup_timeout)

    def start(self) -> None:
        if os.path.exists(self.qmp_sock):
            os.unlink(self.qmp_sock)
        full_cmd = self.qemu_cmd + [
            "-qmp",
            f"unix:{self.qmp_sock},server=on,wait=off",
        ]
        self.proc = subprocess.Popen(
            full_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE
        )
        self.qmp.connect(wait_timeout=self.startup_timeout)

    def snapshot_save(self, tag: str = "detbus_ready") -> None:
        self.qmp.stop()
        self.qmp.savevm(tag)
        self.qmp.cont()

    def snapshot_restore(self, tag: str = "detbus_ready") -> None:
        self.qmp.stop()
        self.qmp.loadvm(tag)
        self.qmp.cont()

    def fast_reset(self) -> None:
        self.qmp.system_reset()

    def close(self) -> None:
        try:
            self.qmp.quit()
        finally:
            self.qmp.close()
        if self.proc is not None:
            try:
                self.proc.wait(timeout=3.0)
            except subprocess.TimeoutExpired:
                self.proc.terminate()
                try:
                    self.proc.wait(timeout=2.0)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
            self.proc = None
        if os.path.exists(self.qmp_sock):
            try:
                os.unlink(self.qmp_sock)
            except OSError:
                pass

    def __enter__(self) -> "QemuSnapshotSession":
        self.start()
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()


def _run_self_test() -> int:
    """Offline mock-QMP protocol test verifying handshake, async events, and savevm/loadvm."""
    with tempfile.TemporaryDirectory(prefix="detbus_qmp_test_") as tmp:
        sock_path = os.path.join(tmp, "qmp.sock")
        seen_cmds: list[str] = []

        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(sock_path)
        srv.listen(1)

        def mock_server() -> None:
            conn, _ = srv.accept()
            with conn:
                f = conn.makefile("rwb", buffering=0)
                f.write(b'{"QMP":{"version":{"qemu":{"major":10,"minor":0,"micro":2}}}}\n')
                for line in f:
                    req = json.loads(line.decode("utf-8"))
                    cmd = req["execute"]
                    seen_cmds.append(cmd)
                    if cmd == "system_reset":
                        # Emit an asynchronous event before returning to verify event skipping
                        f.write(b'{"event":"RESET","data":{"guest":false}}\n')
                    if cmd == "query-status":
                        f.write(b'{"return":{"running":true,"status":"running"}}\n')
                    elif cmd == "human-monitor-command":
                        f.write(b'{"return":""}\n')
                    else:
                        f.write(b'{"return":{}}\n')
                    if cmd == "quit":
                        break

        t = threading.Thread(target=mock_server, daemon=True)
        t.start()

        cli = QmpClient(sock_path, timeout=5.0)
        cli.connect(wait_timeout=5.0)
        st = cli.query_status()
        assert st["running"] is True
        cli.stop()
        cli.savevm("ready")
        cli.loadvm("ready")
        cli.cont()
        cli.system_reset()
        assert any(ev.get("event") == "RESET" for ev in cli.events)
        cli.quit()
        cli.close()
        t.join(timeout=3.0)
        srv.close()

        expected = [
            "qmp_capabilities",
            "query-status",
            "stop",
            "human-monitor-command",
            "human-monitor-command",
            "cont",
            "system_reset",
            "quit",
        ]
        assert seen_cmds == expected, f"Expected {expected}, got {seen_cmds}"
        print("[qemu_qmp] self-test PASS")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="QEMU QMP Snapshot & Reset Controller for detbus")
    parser.add_argument("--self-test", action="store_true", help="Run offline mock QMP self-test")
    parser.add_argument("--qmp-sock", default="", help="Attach to an existing QMP Unix socket")
    parser.add_argument(
        "--action",
        choices=["status", "reset", "savevm", "loadvm", "quit"],
        default="status",
        help="QMP action to run when --qmp-sock is provided",
    )
    parser.add_argument("--tag", default="detbus_ready", help="Snapshot tag for savevm/loadvm")
    args = parser.parse_args()

    if args.self_test:
        return _run_self_test()

    if not args.qmp_sock:
        parser.error("Provide --self-test or --qmp-sock <path>")

    cli = QmpClient(args.qmp_sock)
    try:
        cli.connect()
        if args.action == "status":
            print(json.dumps(cli.query_status()))
        elif args.action == "reset":
            cli.system_reset()
            print("OK reset")
        elif args.action == "savevm":
            cli.stop()
            cli.savevm(args.tag)
            cli.cont()
            print(f"OK savevm {args.tag}")
        elif args.action == "loadvm":
            cli.stop()
            cli.loadvm(args.tag)
            cli.cont()
            print(f"OK loadvm {args.tag}")
        elif args.action == "quit":
            cli.quit()
            print("OK quit")
    finally:
        cli.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
