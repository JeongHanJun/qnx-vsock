# Build with the QNX SDP 8.0 toolchain:  source ~/qnx800/qnxsdp-env.sh && make
# Default target is x86_64 (QEMU). For aarch64: make ARCH=aarch64le

ARCH    ?= x86_64
CC      := qcc -Vgcc_nto$(ARCH)
AR      := nto$(ARCH)-ar
CFLAGS  ?= -O2 -g -Wall -Wextra -Wno-unused-parameter -std=gnu11
CFLAGS  += -Iinclude
OUT     := build/$(ARCH)

all: $(OUT)/vsockd $(OUT)/vsock-cat $(OUT)/vsock-agent $(OUT)/libvsock.a

$(OUT):
	mkdir -p $@

$(OUT)/vsockd: src/vsockd.c src/virtio_pci.c src/virtio.h src/vsock_proto.h include/vsock.h | $(OUT)
	$(CC) $(CFLAGS) -o $@ src/vsockd.c src/virtio_pci.c -lpci

$(OUT)/libvsock.o: lib/libvsock.c include/vsock.h | $(OUT)
	$(CC) $(CFLAGS) -c -o $@ lib/libvsock.c

$(OUT)/libvsock.a: $(OUT)/libvsock.o
	$(AR) rcs $@ $^

$(OUT)/vsock-cat: tools/vsock-cat.c $(OUT)/libvsock.a
	$(CC) $(CFLAGS) -o $@ tools/vsock-cat.c $(OUT)/libvsock.a

$(OUT)/vsock-agent: tools/vsock-agent.c $(OUT)/libvsock.a
	$(CC) $(CFLAGS) -o $@ tools/vsock-agent.c $(OUT)/libvsock.a

clean:
	rm -rf build

.PHONY: all clean
