#!/bin/sh
# Builds vsock-agent and vsock-cat for Linux against an AF_VSOCK shim and drives
# them with host/qvs.py over vsock loopback (CID 1). This checks the agent
# protocol and the host tool before anything runs on QNX.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=$(mktemp -d)
modprobe vsock_loopback 2>/dev/null || true

cc -O1 -g -Wall -I"$here" -I"$root/include" -include linux/vm_sockets.h \
   -o "$out/vsock-agent" "$root/tools/vsock-agent.c" "$here/libvsock_linux.c"

port=5999
"$out/vsock-agent" $port 2>"$out/agent.log" &
agent=$!
trap 'kill $agent 2>/dev/null; rm -rf "$out"' EXIT
sleep 0.3

qvs() { python3 - "$@" <<EOF
import sys; sys.argv[0]="qvs"; sys.argv[1:1]=["--port","$port"]
sys.path.insert(0, "$root/host")
import qvs
sys.exit(qvs.main())
EOF
}

fail=0
check() { if [ "$1" = "$2" ]; then echo "ok   $3"; else echo "FAIL $3: got [$1] want [$2]"; fail=1; fi; }

check "$(qvs --cid 1 run echo hello)" "hello" "run echo"
qvs --cid 1 run 'exit 7' || rc=$?; check "${rc:-0}" "7" "exit status"
check "$(qvs --cid 1 run 'echo err 1>&2' 2>&1)" "err" "stderr"
head -c 3000000 /dev/urandom > "$out/big"
qvs --cid 1 push "$out/big" "$out/big.remote" >/dev/null
qvs --cid 1 pull "$out/big.remote" "$out/big.back" >/dev/null
check "$(cmp -s "$out/big" "$out/big.back" && echo same)" "same" "push+pull 3 MB"
check "$(qvs --cid 1 run 'seq 1 20000' | wc -l | tr -d ' ')" "20000" "long output"
qvs --cid 1 pull /nonexistent "$out/x" 2>/dev/null || rc2=$?; check "${rc2:-0}" "2" "missing file -> error"
exit $fail
