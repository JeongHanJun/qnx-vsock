# Three ways to reach a QNX 8.0 VM from the host

This compares what each setup asks of the host and of the QNX image before the first command runs. It
compares setup, not speed: the QNX non-commercial licence restricts publishing performance evaluations of QNX itself, so the
only figures in this repo are for this project's own code.

## 1. `mkqnximage --run` (the SDP default for QEMU)

Read from the SDP 8.0 scripts that `mkqnximage --run` calls: `host/common/mkqnximage/qemu/check-net`,
`qemu/net.sh` and `qemu/runimage` under `~/qnx800`.

- QEMU is started with `-netdev bridge,br=virbr0 -device virtio-net-pci`, so it needs
  `qemu-bridge-helper`, and `check-net` requires that helper to be owned by root and setuid.
- `/etc/qemu/bridge.conf` (the helper's config) must contain `allow virbr0` (or `allow br0`).
- The bridge must exist: either `virbr0` from libvirt (`apt install libvirt-clients libvirt-daemon-system`)
  or a `br0` that `net.sh` creates with `brctl addbr`, gives `172.31.1.1/24`, and serves with `dnsmasq`
  for DHCP.
- If any check fails, `mkqnximage` runs `net.sh` through `sudo`.
- The image brings up its interface with DHCP; you find the address with `mkqnximage --getip` and log in
  with ssh, which needs a key baked in with `--ssh-ident`.

Root changes on the host: the helper's owner and setuid bit, a line in `bridge.conf`, and a bridge with a
DHCP server (or libvirt, which provides both). Under WSL2 and on shared CI runners these are the steps
that are hardest to get, or not allowed at all.

## 2. QEMU user networking with a forwarded port

```
qemu-system-x86_64 ... -nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:2222-:22
ssh -p 2222 root@127.0.0.1
```

- No root on the host. For a single VM this works well and is the honest alternative to vsock.
- The image still needs a network driver, a DHCP client, sshd and a key.
- Every VM needs its own host port, and you track which port belongs to which VM.
- Any local process can connect to the forwarded port.
- From the guest, the host is `10.0.2.2`.

## 3. qnx-vsock

```
qemu-system-x86_64 ... -nic none -device vhost-vsock-pci,guest-cid=3
python3 host/qvs.py --cid 3 run uname -a
```

- No root changes once the `vhost_vsock` module is loaded (it is part of stock Ubuntu and WSL2 kernels).
  The user needs access to `/dev/vhost-vsock` and `/dev/kvm`.
- The image needs `vsockd` (26456 bytes stripped) and, for `qvs`, `vsock-agent` (14096 bytes stripped).
  No network driver, DHCP or sshd is used.
- The VM's address is the CID on its QEMU command line. Four VMs are CID 3, 4, 5, 6
  (`scripts/fleet.sh 4`).
- vsock is not routable: only this host can connect to the VM.
- From the guest, the host is CID 2.

## When to use which

- You are testing networking code, or you need the VM on a LAN: use a network (1 or 2).
- You want to build, copy and run tests in a VM, especially several at once or in CI, or your image has
  no network stack: use vsock.
