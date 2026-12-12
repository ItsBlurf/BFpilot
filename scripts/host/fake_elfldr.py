#!/usr/bin/env python3
"""Stand-in for elfldr on 127.0.0.1:9021 for host tests only.

Each received payload is saved under FAKE_DIR/received/ and a matching
"payload.elf" process line is appended to FAKE_DIR/procs.txt so the Running
list sees it. Usage: fake_elfldr.py FAKE_DIR [PORT] [START_DELAY_SECONDS]
A start delay reproduces the loader being briefly unavailable after a payload
replaced it (BFpilot must retry refused connections).
"""
import hashlib
import os
import socket
import sys
import time

fake = sys.argv[1]
port = int(sys.argv[2]) if len(sys.argv) > 2 else 9021
delay = float(sys.argv[3]) if len(sys.argv) > 3 else 0.0
os.makedirs(os.path.join(fake, "received"), exist_ok=True)
time.sleep(delay)
srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(("127.0.0.1", port))
srv.listen(8)
print(f"fake elfldr on {port}", flush=True)
next_pid = 5000
count = 0
while True:
    conn, _ = srv.accept()
    data = bytearray()
    conn.settimeout(10)
    try:
        while True:
            chunk = conn.recv(65536)
            if not chunk:
                break
            data += chunk
    except OSError:
        pass
    conn.close()
    count += 1
    sha = hashlib.sha256(data).hexdigest()
    with open(os.path.join(fake, "received", f"{count:03d}-{sha[:16]}.bin"), "wb") as f:
        f.write(data)
    with open(os.path.join(fake, "received.log"), "a") as f:
        f.write(f"{count} {len(data)} {sha}\n")
    # A payload whose first bytes say "STUCK" ignores SIGTERM (stop must force it
    # with SIGKILL).
    behavior = "kill" if data.startswith(b"STUCK") else "term"
    with open(os.path.join(fake, "procs.txt"), "a") as f:
        f.write(f"{next_pid} 100 0 2048 payload.elf {behavior}\n")  # child of elfldr (100)
    print(f"received {len(data)} bytes sha {sha} pid {next_pid}", flush=True)
    next_pid += 1
