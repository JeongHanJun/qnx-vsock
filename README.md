# qnx-vsock

[![tests](https://github.com/JeongHanJun/qnx-vsock/actions/workflows/tests.yml/badge.svg)](https://github.com/JeongHanJun/qnx-vsock/actions/workflows/tests.yml)
![QNX SDP 8.0](https://img.shields.io/badge/QNX%20SDP-8.0-blue)
![license Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-green)

**Run commands and copy files into a QNX 8.0 VM that has no network card.**
qnx-vsock is a virtio-vsock driver for QNX 8.0 guests on QEMU/KVM, plus a small host tool. No bridge,
no DHCP, no IP address, no ssh keys.

![qvs talking to a QNX 8.0 VM started with -nic none](docs/demo.gif)

```
$ qemu-system-x86_64 -enable-kvm -m 1G -nic none -device vhost-vsock-pci,guest-cid=3 -kernel ifs.bin ...
$ qvs run uname -a
QNX noname 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
$ qvs push hello /tmp/hello && qvs run /tmp/hello
hello from QNX: pid 364566, 2 CPU(s), built with qcc
```
(Real output, from [docs/demo-session.txt](docs/demo-session.txt). Latest full QNX run:
[docs/test-runs/2026-12-09-qnx-x86_64.txt](docs/test-runs/2026-12-09-qnx-x86_64.txt).)

Step-by-step tutorial: [Talk to a QNX 8.0 VM without a network](https://github.com/qnx/codelabs/pull/99) (codelab).

## Why

Every time I built something for QNX 8.0 in QEMU, the first job was networking: a bridge or TAP device,
DHCP, finding the VM's IP address, ssh keys, then scp. On my Windows laptop under WSL, that step broke first.
In a CI runner it is the same problem.

Linux, Firecracker and AWS Nitro Enclaves avoid this with vsock: a socket between a VM and its host that
needs no network. QEMU gives the VM a number, its CID (like an IP address, but set on the QEMU command line),
and the host connects to `(CID, port)` like any other socket. QNX SDP 8.0 has no driver for the
device, so I wrote one.

### What it replaces

What the host has to do before it can run one command in the VM
([details and sources](docs/no-network.md)):

| | `mkqnximage --run` (bridge, the SDP default) | QEMU user networking + ssh | qnx-vsock |
|---|---|---|---|
| Root changes on the host | 3 to 4: setuid `qemu-bridge-helper`, `bridge.conf`, a bridge, a DHCP server | none | none once `vhost_vsock` is loaded (it ships with stock Ubuntu and WSL2 kernels) |
| Needed in the QNX image | network driver, DHCP client, sshd, your key | same | `vsockd` (26 KB) and `vsock-agent` (14 KB) |
| How you address the VM | look up its IP (`mkqnximage --getip`) | one forwarded host port per VM | the CID you put on the QEMU line |
| Reachable from | the bridge | any local process, via the host port | only this host |

User networking is a fine choice for one VM when you need the network anyway. vsock is for when you
don't: minimal images, CI runners, several VMs at once.

### Doesn't QNX already have vsock?

QNX Hypervisor has `io-vsock` for guests of the QNX Hypervisor. QNX SDP 8.0 has no vsock driver for a
QNX guest on QEMU/KVM, which is what `mkqnximage --type=qemu` builds and what CI machines run. That is the
gap this fills.

## What you get

| Part | Runs on | What it does |
|---|---|---|
| `vsockd` (`src/`) | QNX 8.0 | Driver for QEMU's `vhost-vsock-pci` device, served as `/dev/vsock` |
| `libvsock` (`lib/`, `include/vsock.h`) | QNX 8.0 | `vsock_connect()`, `vsock_listen()`, `vsock_accept()`; each returns an ordinary fd |
| `vsock-agent` (`tools/`) | QNX 8.0 | Runs commands and moves files for the host |
| `vsock-cat` (`tools/`) | QNX 8.0 | `nc` for vsock: pipe anything in or out of the VM |
| `qvs` (`host/qvs.py`) | Linux host | `qvs run`, `qvs push`, `qvs pull`, `qvs wait`, `qvs bench` |

A connected vsock on QNX is a normal file descriptor: `read()`, `write()`, `poll()`, `select()` and `close()`
work, so existing code can use it once it is connected. The host side is the standard Linux `AF_VSOCK`
socket, so anything that speaks vsock (socat, Python, Go, Rust) can talk to the VM.

## Quick start

Tested with QNX SDP 8.0 (QNX Everywhere non-commercial license), target QEMU x86_64 with KVM, image built by
`mkqnximage`, toolchain `qcc` (gcc 12.2.0, `gcc_ntox86_64`). Host: Ubuntu 24.04 under WSL2 on Windows 11,
QEMU 8.2.2. The host needs `/dev/vhost-vsock` (`modprobe vhost_vsock`).

```
source ~/qnx800/qnxsdp-env.sh
make                                   # build/x86_64/vsockd, vsock-agent, vsock-cat, libvsock.a
sh scripts/build-image.sh ~/qnxvm      # mkqnximage image that starts vsockd and vsock-agent at boot
sh scripts/run-vm.sh 3 ~/qnxvm         # QEMU with -nic none and a vsock device, CID 3

# in another terminal on the host
python3 host/qvs.py --cid 3 wait
python3 host/qvs.py --cid 3 run uname -a
```

Use it from a script or CI job (exit status passes through):

```
sh scripts/run-vm.sh 3 ~/qnxvm </dev/null >vm.log 2>&1 &
python3 host/qvs.py --cid 3 wait --timeout 120
python3 host/qvs.py --cid 3 push build/my_test /tmp/my_test
python3 host/qvs.py --cid 3 run /tmp/my_test
```

To add the driver to your own image, put `vsockd` in the image, start it from your startup script
(`vsockd -d`), and add `-device vhost-vsock-pci,guest-cid=N` to the QEMU command line.

## Tests

`tests/qnx/run_tests.py CID` runs against a booted VM, over vsock only:

```
ok    guest is QNX 8.0 and has no network card
ok    exit status and stderr come back
ok    200000 lines of output arrive complete
ok    guest connects out to the host (CID 2)
ok    1 MiB host -> guest listener, poll() path, checksum matches
ok    connect to a port nobody listens on fails with ECONNREFUSED
ok    host closes mid-stream: guest reader sees end of stream, driver keeps running
ok    Ctrl-C on a blocked read returns at once (unblock handler)
ok    50 parallel commands, all answered
ok    driver killed and restarted: new connections work again

10 of 10 tests passed (QNX 8.0 x86_64 on QEMU/KVM, CID 3)
```

`scripts/fleet.sh 4` boots four VMs (CID 3 to 6), none with a network card, and runs the suite in all of
them at once from one host:

```
CID 5: noname 8.0.0 - 10 of 10 tests passed (QNX 8.0 x86_64 on QEMU/KVM, CID 5)
CID 6: noname 8.0.0 - 10 of 10 tests passed (QNX 8.0 x86_64 on QEMU/KVM, CID 6)
CID 3: noname 8.0.0 - 10 of 10 tests passed (QNX 8.0 x86_64 on QEMU/KVM, CID 3)
CID 4: noname 8.0.0 - 10 of 10 tests passed (QNX 8.0 x86_64 on QEMU/KVM, CID 4)
```

Two more suites run without QNX, so they run in [GitHub Actions](.github/workflows/tests.yml) on every push:
`tests/linux-guest/` checks the virtio transport code (`src/virtio_pci.c`, the same file `vsockd` uses)
against QEMU's real `vhost-vsock-pci` device from a tiny Linux guest, echoing 1 byte to 3 MiB, and
`tests/linux-shim/` checks the agent and `qvs` over Linux vsock loopback. The QNX suite needs QNX SDP 8.0,
so I run it locally and commit the output to [docs/test-runs/](docs/test-runs/).

`qvs bench` measures this project's own path (host, vsockd, agent) on my laptop under QEMU/KVM: a command
round trip takes about 6 to 7 ms (median of 20), and copying 16 MiB runs at about 160 to 260 MiB/s into
the VM and 95 to 140 MiB/s out of it, depending on the run. These are numbers for this code, not for QNX.

## How it works

- **PCI.** `vsockd` finds the device (1af4:1053) with `pci_device_find()`, attaches with
  `pci_device_attach()`, reads the BARs with `pci_device_read_ba()` and walks the virtio capabilities in
  config space to map the common, notify, ISR and device-config regions (`src/virtio_pci.c`).
- **Virtqueues.** Three split rings (receive, transmit, events) in physically contiguous memory
  (`mmap(MAP_PHYS | MAP_ANON)` + `mem_offset64()`). Each descriptor owns one 4 KiB + 44-byte buffer, because a
  vsock packet is at most a 44-byte header plus 4 KiB of data.
- **One thread, no locks.** The device interrupt is attached with `InterruptAttachEvent()` and delivered as a
  pulse to the resource manager's own channel, next to client messages. `pidin` shows vsockd's thread in
  RECEIVE and its interrupt in INTR. A 100 ms timer pulse handles connect and close timeouts.
- **Blocking calls are deferred replies.** A `read()` with no data, a `write()` with no peer credit, a
  `connect()` waiting for the peer, an `accept()` with an empty queue: the handler returns
  `_RESMGR_NOREPLY` and keeps the `rcvid`. The client stays reply-blocked until the packet that unblocks it
  arrives, then gets `MsgReply()` / `MsgReplyv()` / `MsgError()`. Ctrl-C goes through the resource manager's
  unblock handler, which answers `EINTR`.
- **poll() and select()** come from `iofunc_notify()` / `iofunc_notify_trigger()`.
- **Flow control** follows the virtio spec: every packet carries `buf_alloc` and `fwd_cnt`, a writer never
  sends more than the peer has room for, and a reader sends a credit update after consuming a quarter of
  its buffer.
- **accept() without a new fd.** A devctl cannot create a file descriptor, so `DCMD_VSOCK_ACCEPT` returns a
  token, and `vsock_accept()` opens `/dev/vsock` again and claims the connection with `DCMD_VSOCK_ADOPT`.

## Limits

- Stream sockets only (no `SOCK_SEQPACKET`), and the API is `vsock_*()` calls rather than
  `socket(AF_VSOCK, ...)`, because the driver is a resource manager, not an io-sock module.
- x86_64 with the PCI transport only, so far. aarch64 under QEMU `virt` would need the virtio-mmio transport.
- Legacy INTx interrupt, no MSI-X.

## License

Apache-2.0
