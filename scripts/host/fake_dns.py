#!/usr/bin/env python3
"""Fake public DNS server for the GitHub-only DNS host test.

Usage: fake_dns.py PORT LOGFILE. Logs every queried name. Answers:
  api.github.com        a reply with a wrong id first (must be ignored),
                        wrong question, unrelated A, then CNAME + A 127.0.0.1
  codeload.github.com   NXDOMAIN
  raw.githubusercontent.com  A 0.0.0.0 (a blocked-style answer)
  anything else         A 127.0.0.1
"""
import socket
import struct
import sys

port, log = int(sys.argv[1]), sys.argv[2]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(("127.0.0.1", port))
print("fake dns ready", flush=True)


def name_at(m, at):
    labels = []
    while m[at]:
        n = m[at]
        labels.append(m[at + 1:at + 1 + n].decode())
        at += 1 + n
    return ".".join(labels), at + 1


def reply(qid, question, rcode=0, answers=b"", count=0):
    head = struct.pack(">HHHHHH", qid, 0x8180 | rcode, 1, count, 0, 0)
    return head + question + answers


def a_record(ip):
    return b"\xc0\x0c" + struct.pack(">HHIH", 1, 1, 60, 4) + socket.inet_aton(ip)


while True:
    m, peer = s.recvfrom(1500)
    qid = struct.unpack(">H", m[:2])[0]
    name, end = name_at(m, 12)
    question = m[12:end + 4]
    with open(log, "a") as f:
        f.write(name + "\n")
    if name == "api.github.com":
        s.sendto(reply(qid ^ 0x5555, question, answers=a_record("6.6.6.6"), count=1), peer)
        # Matching ID alone must not turn a wrong question into a DNS failure.
        s.sendto(reply(qid, question[:1] + b"x" + question[2:], rcode=3), peer)
        target = b"\x03lb1\x06github\x03com\x00"
        cname = b"\xc0\x0c" + struct.pack(">HHIH", 5, 1, 60, len(target)) + target
        a = target + struct.pack(">HHIH", 1, 1, 60, 4) + socket.inet_aton("127.0.0.1")
        # github.com (suffix at offset 16) is not the requested api.github.com.
        other = b"\xc0\x10" + a_record("6.6.6.6")[2:]
        s.sendto(reply(qid, question, answers=other + cname + a, count=3), peer)
    elif name == "codeload.github.com":
        s.sendto(reply(qid, question, rcode=3), peer)
    elif name == "raw.githubusercontent.com":
        s.sendto(reply(qid, question, answers=a_record("0.0.0.0"), count=1), peer)
    else:
        s.sendto(reply(qid, question, answers=a_record("127.0.0.1"), count=1), peer)
