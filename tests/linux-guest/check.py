import os, socket, sys, time
cid = int(sys.argv[1]); ok = True
for size in (1, 4096, 4097, 65536, 3 * 1024 * 1024):
    data = os.urandom(size)
    s = socket.socket(socket.AF_VSOCK, socket.SOCK_STREAM); s.settimeout(10)
    s.connect((cid, 1234))
    got = bytearray(); t = time.perf_counter(); sent = 0
    s.setblocking(True)
    import threading
    th = threading.Thread(target=s.sendall, args=(data,)); th.start()
    while len(got) < size:
        c = s.recv(65536)
        if not c: break
        got += c
    th.join(); s.close()
    same = bytes(got) == data; ok &= same
    print(f"{'ok  ' if same else 'FAIL'} echo {size} bytes ({(time.perf_counter()-t)*1000:.0f} ms)")
sys.exit(0 if ok else 1)
