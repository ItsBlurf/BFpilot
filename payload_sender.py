#!/usr/bin/env python3
"""Send a payload to an ELF loader on the PS5."""
import argparse
import socket
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", help="address of the PS5")
    parser.add_argument("port", nargs="?", type=int, default=9021, help="port of the loader (default: 9021)")
    parser.add_argument("file", type=Path, help="payload to send, for example bfpilot.elf")
    args = parser.parse_args()
    data = args.file.read_bytes()
    with socket.create_connection((args.host, args.port), timeout=30) as connection:
        connection.sendall(data)
    print(f"Sent {len(data)} bytes to {args.host}:{args.port}")


if __name__ == "__main__":
    main()
