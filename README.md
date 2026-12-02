# qnx-vsock

A virtio-vsock driver for QNX 8.0. Run commands and copy files into a QNX VM from the host, with no network card in the VM.

<!-- TODO(before publish): GIF of `qvs run uname -a` against a VM started with -nic none -->

```
$ qemu-system-x86_64 ... -nic none -device vhost-vsock-pci,guest-cid=3
$ qvs run uname -a
<real output goes here after the first boot>
```

## Why

Every time I built something for QNX 8.0 in QEMU, the first job was networking: a bridge or TAP device,
DHCP, finding the VM's IP, ssh keys, then scp. On a laptop under WSL, and in CI runners, that is the step
that breaks.

Linux, Firecracker and AWS Nitro Enclaves solved this with vsock: a socket between a VM and its host that
needs no network at all. The VM gets a number (its CID) on the QEMU command line, and the host connects to
it like any socket. QNX 8.0 had no driver for it. This repo adds one.

## What is in here

| Part | Runs on | What it does |
|---|---|---|
| `src/vsockd.c`, `src/virtio_pci.c` | QNX 8.0 | Driver for QEMU's `vhost-vsock-pci` device, served as `/dev/vsock` by a resource manager |
| `lib/libvsock.c`, `include/vsock.h` | QNX 8.0 | `vsock_connect()`, `vsock_listen()`, `vsock_accept()` returning ordinary file descriptors |
| `tools/vsock-agent.c` | QNX 8.0 | Small agent: runs commands, receives and sends files |
| `tools/vsock-cat.c` | QNX 8.0 | `nc` for vsock |
| `host/qvs.py` | Linux host | `qvs run`, `qvs push`, `qvs pull`, `qvs wait` |

A connected vsock is a normal fd on QNX: `read()`, `write()`, `poll()`, `select()`, `close()` all work, so
existing code can use it after the connect.

## Build and run

Tested with: QNX SDP 8.0 (QNX Everywhere non-commercial license), target QEMU x86_64 (KVM) built with
`mkqnximage`, toolchain `qcc -Vgcc_ntox86_64`, host Ubuntu 24.04 under WSL2 on Windows 11.

```
source ~/qnx800/qnxsdp-env.sh
make                                # build/x86_64/vsockd, vsock-agent, vsock-cat, libvsock.a
```
<!-- TODO: image + run steps once verified, copied from the real session -->

## How it works

<!-- TODO: short version of the design after it runs: PCI attach, virtqueues, pulses, deferred replies -->

## Tests

`tests/linux-shim/run.sh` builds the agent for Linux against `AF_VSOCK` and checks it with the host tool over
vsock loopback, so the protocol can be tested without a QNX VM.

## License

Apache-2.0
