# qnx-vsock

A virtio-vsock driver for QNX 8.0. With it, the host can run commands and copy files into a QNX virtual
machine that has no network card.

![qvs talking to a QNX 8.0 VM started with -nic none](docs/demo.gif)

```
$ qemu-system-x86_64 -enable-kvm -m 1G -nic none -device vhost-vsock-pci,guest-cid=3 -kernel ifs.bin ...
$ qvs run uname -a
QNX noname 8.0.0 2026/10/30-09:10:05EDT x86pc x86_64
$ qvs push hello /tmp/hello && qvs run /tmp/hello
hello from QNX: pid 364566, 2 CPU(s), built with qcc
```
(Real output, from [docs/demo-session.txt](docs/demo-session.txt).)

## Why

Every time I built something for QNX 8.0 in QEMU, the first job was networking: a bridge or TAP device,
DHCP, finding the VM's IP address, ssh keys, then scp. On my Windows laptop under WSL, that step broke first.
In a CI runner it is the same problem.

Linux, Firecracker and AWS Nitro Enclaves avoid this with vsock: a socket between a VM and its host that
needs no network. QEMU gives the VM a number, its CID (like an IP address, but set on the QEMU command line),
and the host connects to `(CID, port)` like any other socket. QNX 8.0 had no driver for the device, so I
wrote one.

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

## Try it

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

`tests/linux-guest/` checks the virtio transport code (`src/virtio_pci.c`) against the same QEMU device from
a tiny Linux guest, and `tests/linux-shim/` checks the agent protocol without any VM.

`qvs bench` measures this project's own path (host, vsockd, agent) on my laptop under QEMU/KVM: a command
round trip takes about 7 ms (median of 20), and copying 16 MiB runs at about 196 MiB/s into the VM and
131 MiB/s out of it. These are numbers for this code, not for QNX.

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
