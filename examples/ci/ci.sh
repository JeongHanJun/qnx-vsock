#!/bin/sh
# CI job: build the tests with qcc, boot QNX 8.0 with no network card, run each test over vsock.
# The job fails if any test exits non-zero.
#   sh examples/ci/ci.sh [VM_DIR]     (VM_DIR: image from scripts/build-image.sh, default ~/qnxvm)
# Needs QNX SDP 8.0 (qcc on PATH: source qnxsdp-env.sh), QEMU/KVM and the vhost_vsock module.
set -u
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
vm=${1:-$HOME/qnxvm}
qvs() { python3 "$repo/host/qvs.py" --cid 3 "$@"; }
cd "$here"
rm -rf build && mkdir build
for t in tests/t_*.c; do
  qcc -Vgcc_ntox86_64 -Isrc -Itests -o build/$(basename $t .c) $t src/*.c || exit 2
done
echo "built $(ls build | wc -l) tests with qcc"
sh "$repo/scripts/run-vm.sh" 3 "$vm" </dev/null >vm.log 2>&1 &
qvs wait --timeout 120 >/dev/null 2>&1 && echo "QNX VM up (CID 3, -nic none)"
fail=0; n=0
for b in build/t_*; do
  t=$(basename $b); n=$((n+1))
  qvs push $b /tmp/$t >/dev/null
  out=$(qvs run /tmp/$t 2>&1); rc=$?
  if [ $rc -eq 0 ]; then echo "ok    $t"; else echo "FAIL  $t  exit $rc: $out"; fail=$((fail+1)); fi
done
pkill -f 'guest-cid=3'; sleep 1
echo "$((n-fail)) of $n passed"
[ $fail -eq 0 ]
