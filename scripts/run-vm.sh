#!/bin/sh
# Boot the image with NO network card and a vsock device. Serial console on stdio.
#   scripts/run-vm.sh [CID] [VM_DIR]
set -eu
cid=${1:-3}
vm=${2:-$HOME/qnxvm}
modprobe vhost_vsock 2>/dev/null || true
cd "$vm"
exec qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -m 1G -nographic \
  -nic none \
  -device vhost-vsock-pci,guest-cid="$cid" \
  -kernel output/ifs.bin -drive file=output/disk-qemu.vmdk,if=ide,id=drv0,snapshot=on \
  -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
  -serial mon:stdio
