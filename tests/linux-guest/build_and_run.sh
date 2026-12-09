#!/bin/sh
# Builds a tiny Linux initramfs with guest_echo, boots it in QEMU with a vhost-vsock
# device (CID 3) and no network, then runs check.py from the host.
#   GUEST_KERNEL=/path/to/vmlinuz  any Linux kernel with virtio-pci (default: newest /boot/vmlinuz-*)
#   ACCEL=tcg                      if the host has no /dev/kvm
set -eu
here=$(cd "$(dirname "$0")" && pwd); root=$(cd "$here/../.." && pwd); w=/tmp/vsock-guest
rm -rf $w && mkdir -p $w/rd/bin $w/rd/proc $w/rd/sys $w/rd/dev
gcc -static -O1 -g -Wall -I"$here/shim" -I"$root/src" -include sys/types.h -o $w/rd/bin/guest_echo \
    "$here/guest_echo.c" "$root/src/virtio_pci.c" "$here/shim/shim.c"
cp "$(command -v busybox)" $w/rd/bin/busybox
cat > $w/rd/init <<'EOI'
#!/bin/busybox sh
/bin/busybox mount -t proc proc /proc; /bin/busybox mount -t sysfs sys /sys
exec /bin/guest_echo
EOI
chmod +x $w/rd/init
(cd $w/rd && find . | cpio -o -H newc 2>/dev/null | gzip) > $w/initrd.gz
modprobe vhost_vsock 2>/dev/null || true
kernel=${GUEST_KERNEL:-$(ls -1 /boot/vmlinuz-* | sort -V | tail -1)}
if [ -n "${ACCEL:-}" ]; then accel="-accel $ACCEL"; elif [ -w /dev/kvm ]; then accel=-enable-kvm; else accel="-accel tcg"; fi
qemu-system-x86_64 $accel -m 512 -smp 1 -nographic -nic none -no-reboot \
  -kernel "$kernel" -initrd $w/initrd.gz \
  -append "console=ttyS0 quiet hugepages=4 panic=-1" \
  -device vhost-vsock-pci,guest-cid=3 > $w/console.log 2>&1 &
q=$!
trap 'kill $q 2>/dev/null' EXIT
for i in $(seq 1 240); do grep -q "GUEST READY" $w/console.log && break; sleep 0.5; done
grep -E "GUEST READY|vsockd|failed|error" $w/console.log || { tail -20 $w/console.log; exit 1; }
python3 "$here/check.py" 3
sleep 0.5; grep -E "REQUEST|SHUTDOWN" $w/console.log | tail -4
