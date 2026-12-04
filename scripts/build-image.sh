#!/bin/sh
# Build a QNX 8.0 x86_64 QEMU image that starts vsockd and vsock-agent at boot.
# Needs: source ~/qnx800/qnxsdp-env.sh ; make
set -eu
repo=$(cd "$(dirname "$0")/.." && pwd)
vm=${1:-$HOME/qnxvm}
mkdir -p "$vm/local/snippets" && cd "$vm"
cat > local/snippets/system_files.custom <<X
[perms=755] bin/vsockd=$repo/build/x86_64/vsockd
[perms=755] bin/vsock-agent=$repo/build/x86_64/vsock-agent
[perms=755] bin/vsock-cat=$repo/build/x86_64/vsock-cat
X
cat > local/snippets/post_start.custom <<X
vsockd -v -d
vsock-agent &
X
mkqnximage --noprompt --force --type=qemu --arch=x86_64 --ssh-ident=none --build
