#!/bin/sh
# Boot N QNX VMs (CID 3..N+2), none with a network card, run the test suite in all of
# them over vsock at the same time, print one line per VM, then stop them.
#   scripts/fleet.sh [N] [VM_DIR]
set -u
n=${1:-4}
vm=${2:-$HOME/qnxvm}
repo=$(cd "$(dirname "$0")/.." && pwd)
modprobe vhost_vsock 2>/dev/null || true
pids=""
for i in $(seq 1 "$n"); do
  cid=$((i + 2))
  qemu-system-x86_64 -enable-kvm -cpu host -smp 1 -m 512M -nographic -nic none \
    -device vhost-vsock-pci,guest-cid=$cid \
    -kernel "$vm/output/ifs.bin" -drive file="$vm/output/disk-qemu.vmdk",if=ide,id=drv0,snapshot=on \
    -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
    -serial file:/tmp/qnx-cid$cid.log -monitor none </dev/null >/dev/null 2>&1 &
  pids="$pids $!"
done
trap 'kill $pids 2>/dev/null' EXIT
for i in $(seq 1 "$n"); do python3 "$repo/host/qvs.py" --cid $((i + 2)) wait --timeout 90 2>/dev/null; done
tests=""
for i in $(seq 1 "$n"); do
  cid=$((i + 2))
  ( python3 "$repo/tests/qnx/run_tests.py" $cid > /tmp/fleet-cid$cid.out 2>&1
    echo "CID $cid: $(python3 "$repo/host/qvs.py" --cid $cid run uname -n -r) - $(tail -1 /tmp/fleet-cid$cid.out)" ) &
  tests="$tests $!"
done
wait $tests
kill $pids 2>/dev/null
