#!/usr/bin/env python3
"""qvs - talk to a QNX 8.0 VM over vsock (no network needed).

    qvs [--cid N] run "uname -a"
    qvs [--cid N] push LOCAL REMOTE
    qvs [--cid N] pull REMOTE LOCAL
    qvs [--cid N] wait [--timeout S]      wait until the agent answers
    qvs [--cid N] bench [--mb N]          time our own vsock path (QEMU numbers only)

Talks to vsock-agent in the guest (default port 5000). Linux host only:
QEMU needs -device vhost-vsock-pci,guest-cid=N and /dev/vhost-vsock.

SPDX-License-Identifier: Apache-2.0
"""
import argparse
import os
import socket
import struct
import sys
import time

PORT = 5000


def connect(cid, port=None, timeout=10.0):
    port = PORT if port is None else port
    s = socket.socket(socket.AF_VSOCK, socket.SOCK_STREAM)
    s.settimeout(timeout)
    s.connect((cid, port))
    s.settimeout(None)
    return s


def send_frame(s, kind, data=b""):
    s.sendall(struct.pack("<cI", kind, len(data)) + data)


def recv_exact(s, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = s.recv(n - len(buf))
        if not chunk:
            raise ConnectionError("agent closed the connection")
        buf += chunk
    return bytes(buf)


def recv_frame(s):
    kind, length = struct.unpack("<cI", recv_exact(s, 5))
    return kind, recv_exact(s, length) if length else b""


def run(cid, command, out=sys.stdout.buffer, err=sys.stderr.buffer):
    with connect(cid) as s:
        send_frame(s, b"R", command.encode())
        while True:
            kind, data = recv_frame(s)
            if kind == b"O":
                out.write(data)
                out.flush()
            elif kind == b"E":
                err.write(data)
                err.flush()
            elif kind == b"X":
                return struct.unpack("<i", data)[0]
            elif kind == b"!":
                raise RuntimeError(data.decode(errors="replace"))


def push(cid, local, remote):
    size = os.path.getsize(local)
    with connect(cid) as s, open(local, "rb") as f:
        send_frame(s, b"P", remote.encode())
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            send_frame(s, b"D", chunk)
        send_frame(s, b"Z")
        kind, data = recv_frame(s)
        if kind == b"!":
            raise RuntimeError(data.decode(errors="replace"))
    return size


def pull(cid, remote, local):
    total = 0
    with connect(cid) as s, open(local, "wb") as f:
        send_frame(s, b"G", remote.encode())
        while True:
            kind, data = recv_frame(s)
            if kind == b"D":
                f.write(data)
                total += len(data)
            elif kind == b"Z":
                return total
            elif kind == b"!":
                raise RuntimeError(data.decode(errors="replace"))


def wait(cid, timeout):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            with connect(cid, timeout=1.0):
                return True
        except OSError:
            time.sleep(0.2)
    return False


def bench(cid, megabytes):
    """Measure this project's own path: host -> vsockd -> agent -> /dev/null."""
    payload = os.urandom(1 << 20)
    rtts = []
    for _ in range(20):
        t = time.perf_counter()
        run(cid, "true", out=open(os.devnull, "wb"), err=open(os.devnull, "wb"))
        rtts.append((time.perf_counter() - t) * 1000)
    tmp = "/tmp/qvs-bench.bin"
    with open(tmp, "wb") as f:
        for _ in range(megabytes):
            f.write(payload)
    t = time.perf_counter()
    push(cid, tmp, "/tmp/qvs-bench.bin")
    up = megabytes / (time.perf_counter() - t)
    t = time.perf_counter()
    pull(cid, "/tmp/qvs-bench.bin", tmp + ".back")
    down = megabytes / (time.perf_counter() - t)
    same = open(tmp, "rb").read() == open(tmp + ".back", "rb").read()
    rtts.sort()
    print(f"run 'true' round trip: median {rtts[len(rtts)//2]:.1f} ms, worst {rtts[-1]:.1f} ms (20 runs)")
    print(f"push {megabytes} MiB: {up:.1f} MiB/s   pull: {down:.1f} MiB/s   data identical: {same}")
    print("measured on QEMU/KVM; these are numbers for this project's code, not for QNX itself")
    return 0 if same else 1


def main():
    ap = argparse.ArgumentParser(prog="qvs", description=__doc__.splitlines()[0])
    ap.add_argument("--cid", type=int, default=int(os.environ.get("QVS_CID", "3")))
    ap.add_argument("--port", type=int, default=5000)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("run"); p.add_argument("command", nargs=argparse.REMAINDER)
    p = sub.add_parser("push"); p.add_argument("local"); p.add_argument("remote")
    p = sub.add_parser("pull"); p.add_argument("remote"); p.add_argument("local")
    p = sub.add_parser("wait"); p.add_argument("--timeout", type=float, default=60)
    p = sub.add_parser("bench"); p.add_argument("--mb", type=int, default=16)
    a = ap.parse_args()
    globals()["PORT"] = a.port

    try:
        if a.cmd == "run":
            return run(a.cid, " ".join(a.command))
        if a.cmd == "push":
            n = push(a.cid, a.local, a.remote)
            print(f"{a.local} -> cid {a.cid}:{a.remote} ({n} bytes)")
            return 0
        if a.cmd == "pull":
            n = pull(a.cid, a.remote, a.local)
            print(f"cid {a.cid}:{a.remote} -> {a.local} ({n} bytes)")
            return 0
        if a.cmd == "wait":
            ok = wait(a.cid, a.timeout)
            print("agent is up" if ok else "no answer", file=sys.stderr)
            return 0 if ok else 1
        if a.cmd == "bench":
            return bench(a.cid, a.mb)
    except (OSError, RuntimeError, ConnectionError) as e:
        print(f"qvs: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
