#!/usr/bin/env python3
"""End-to-end tests against a running QNX 8.0 VM (scripts/run-vm.sh), driven from the host.

    python3 tests/qnx/run_tests.py [CID]

Each test talks to the VM only over vsock: commands go through vsock-agent,
and the data paths under test use vsock-cat in the guest and AF_VSOCK on the host.
"""
import os
import socket
import sys
import threading
import time
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "host"))
import qvs  # noqa: E402

CID = int(sys.argv[1]) if len(sys.argv) > 1 else 3
# host-side ports and temp files are per CID so several VMs can be tested at once
BASE = 20000 + CID * 100
TMP = f"/tmp/qvs-test-cid{CID}"
os.makedirs(TMP, exist_ok=True)
results = []


def sh(cmd, timeout=30):
    """Run a shell command in the guest, return (exit code, stdout, stderr)."""
    import io
    out, err = io.BytesIO(), io.BytesIO()
    box = {}

    def go():
        try:
            box["rc"] = qvs.run(CID, cmd, out=out, err=err)
        except Exception as e:  # noqa: BLE001
            box["error"] = e

    t = threading.Thread(target=go, daemon=True)
    t.start()
    t.join(timeout)
    if t.is_alive():
        raise TimeoutError(cmd)
    if "error" in box:
        raise box["error"]
    return box["rc"], out.getvalue().decode(errors="replace"), err.getvalue().decode(errors="replace")


def host_listener(port):
    s = socket.socket(socket.AF_VSOCK, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind((socket.VMADDR_CID_ANY, port))
    s.listen(4)
    s.settimeout(15)
    return s


def recv_all(c):
    buf = bytearray()
    while True:
        b = c.recv(65536)
        if not b:
            return bytes(buf)
        buf += b


def test(name):
    def wrap(fn):
        t = time.perf_counter()
        try:
            fn()
            results.append((name, True, ""))
            print(f"ok    {name} ({(time.perf_counter() - t) * 1000:.0f} ms)")
        except Exception as e:  # noqa: BLE001
            results.append((name, False, repr(e)))
            print(f"FAIL  {name}: {e!r}")
        return fn
    return wrap


@test("guest is QNX 8.0 and has no network card")
def _():
    rc, out, _ = sh("uname -sr; ifconfig -l")
    assert rc == 0 and out.startswith("QNX 8.0"), out
    assert "vtnet" not in out and "em0" not in out, out


@test("exit status and stderr come back")
def _():
    rc, out, err = sh("echo out; echo err 1>&2; exit 3")
    assert (rc, out, err) == (3, "out\n", "err\n"), (rc, out, err)


@test("200000 lines of output arrive complete")
def _():
    rc, out, _ = sh("seq 1 200000 2>/dev/null || awk 'BEGIN{for(i=1;i<=200000;i++)print i}'")
    lines = out.split()
    assert rc == 0 and len(lines) == 200000 and lines[-1] == "200000", (rc, len(lines))


@test("guest connects out to the host (CID 2)")
def _():
    ls = host_listener(BASE + 1)
    box = {}

    def accept():
        c, addr = ls.accept()
        box["data"], box["peer"] = recv_all(c), addr
        c.close()

    t = threading.Thread(target=accept)
    t.start()
    rc, _, err = sh(f"echo hello-from-qnx | vsock-cat 2 {BASE + 1}")
    t.join(15)
    ls.close()
    assert rc == 0, err
    assert box.get("data") == b"hello-from-qnx\n", box
    assert box["peer"][0] == CID, box


@test("1 MiB host -> guest listener, poll() path, checksum matches")
def _():
    data = os.urandom(1 << 20)
    threading.Thread(target=lambda: sh(f"vsock-cat -l {BASE + 2} > /tmp/in.bin", timeout=30), daemon=True).start()
    time.sleep(0.5)
    s = socket.socket(socket.AF_VSOCK, socket.SOCK_STREAM)
    s.settimeout(10)
    s.connect((CID, BASE + 2))
    s.sendall(data)
    s.shutdown(socket.SHUT_WR)
    recv_all(s)
    s.close()
    time.sleep(0.5)
    qvs.pull(CID, "/tmp/in.bin", f"{TMP}/in.back")
    assert zlib.crc32(open(f"{TMP}/in.back", "rb").read()) == zlib.crc32(data)


@test("connect to a port nobody listens on fails with ECONNREFUSED")
def _():
    rc, _, err = sh(f"vsock-cat 2 {BASE + 99} </dev/null")
    assert rc != 0 and "refused" in err.lower(), (rc, err)


@test("host closes mid-stream: guest reader sees end of stream, driver keeps running")
def _():
    threading.Thread(target=lambda: sh(f"vsock-cat -l {BASE + 3} > /tmp/half.bin; echo done > /tmp/half.done",
                                       timeout=30), daemon=True).start()
    time.sleep(0.5)
    s = socket.socket(socket.AF_VSOCK, socket.SOCK_STREAM)
    s.connect((CID, BASE + 3))
    s.sendall(b"x" * 10000)
    s.close()  # no shutdown first
    time.sleep(1.0)
    rc, out, _ = sh("cat /tmp/half.done; ls -l /tmp/half.bin")
    assert "done" in out and "10000" in out, out


@test("Ctrl-C on a blocked read returns at once (unblock handler)")
def _():
    ls = host_listener(BASE + 4)
    holder = {}
    threading.Thread(target=lambda: holder.setdefault("c", ls.accept()), daemon=True).start()
    rc, out, _ = sh(f"vsock-cat 2 {BASE + 4} </dev/null & p=$!; sleep 1; kill -INT $p; sleep 0.5; "
                    "kill -0 $p 2>/dev/null && echo still-running || echo gone")
    ls.close()
    assert "gone" in out, out
    rc, out, _ = sh("echo alive")
    assert out == "alive\n"


@test("50 parallel commands, all answered")
def _():
    errs = []

    def one(i):
        try:
            rc, out, _ = sh(f"echo {i}")
            if rc != 0 or out.strip() != str(i):
                errs.append((i, rc, out))
        except Exception as e:  # noqa: BLE001
            errs.append((i, e))

    ts = [threading.Thread(target=one, args=(i,)) for i in range(50)]
    [t.start() for t in ts]
    [t.join(60) for t in ts]
    assert not errs, errs[:3]


@test("driver killed and restarted: new connections work again")
def _():
    # restart both from a detached shell, since the agent we talk to dies with the driver
    try:
        sh("(sleep 1; slay -f vsock-agent; slay -f vsockd; sleep 1; vsockd -d; sleep 0.5; vsock-agent &) "
           ">/dev/null 2>&1 &", timeout=10)
    except Exception:  # noqa: BLE001
        pass
    time.sleep(1.5)
    assert qvs.wait(CID, 20), "agent did not come back"
    rc, out, _ = sh("pidin -p vsockd -f a | tail -1")
    assert rc == 0 and out.strip(), out


passed = sum(1 for r in results if r[1])
print(f"\n{passed} of {len(results)} tests passed (QNX 8.0 x86_64 on QEMU/KVM, CID {CID})")
sys.exit(0 if passed == len(results) else 1)
