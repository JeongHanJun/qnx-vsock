# Example: a CI job that tests QNX code over vsock

`ci.sh` is the kind of job a CI runner can run for code that targets QNX: build the tests with `qcc`,
boot a QNX 8.0 VM with **no network card** (`-nic none`), push each test binary over vsock, run it and
read its exit code. The job exits non-zero if any test fails.

The code under test (`src/`) is small on purpose: a ring buffer, CRC-16/CCITT and a saturating add.
`tests/` has five test programs; each prints a message and exits 1 on failure.

## Requirements

It runs locally, not on GitHub-hosted runners, because it needs:

- QNX SDP 8.0 (`qcc`; `source qnxsdp-env.sh` first)
- QEMU with KVM and the `vhost_vsock` module (run as root, or with access to `/dev/kvm` and `/dev/vhost-vsock`)
- a QNX image with vsockd and vsock-agent, built by `scripts/build-image.sh` (default location `~/qnxvm`)

## Run

```sh
sh examples/ci/ci.sh ~/qnxvm; echo "CI exit code: $?"
```

Expected output:

```
built 5 tests with qcc
QNX VM up (CID 3, -nic none)
ok    t_clock
ok    t_crc16
ok    t_ringbuf_basic
ok    t_ringbuf_wrap
ok    t_sat16
5 of 5 passed
CI exit code: 0
```

## Fail, then fix

`breaking-commit.patch` is the change shown in the demo video: the ring buffer's head index wraps at
`RB_CAP - 1` instead of `RB_CAP`. Apply it and run the job again:

```sh
git apply examples/ci/breaking-commit.patch
sh examples/ci/ci.sh ~/qnxvm; echo "CI exit code: $?"
```

```
FAIL  t_ringbuf_wrap  exit 1: ringbuf wrap: frame 7 came out as 0
4 of 5 passed
CI exit code: 1
```

Undo it with `git apply -R examples/ci/breaking-commit.patch` and the job passes again.
