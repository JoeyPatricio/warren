"""Sends Hutch one raw request and prints the reply's code and size.

Usage: client.py <type> <payload hex> [seconds before reading] [bytes/s]
"""

import socket
import struct
import sys
import time


def frame(kind, payload):
    return struct.pack(">IBBI", 6 + len(payload), 1, kind, 1) + payload


def read_exactly(sock, size, rate):
    data = b""
    while len(data) < size:
        chunk = sock.recv(min(size - len(data), 4096))
        if not chunk:
            sys.exit("closed")
        data += chunk
        if rate:
            time.sleep(len(chunk) / rate)
    return data


def read_payload(sock, rate=0):
    (length,) = struct.unpack(">I", read_exactly(sock, 4, 0))
    return read_exactly(sock, length, rate)[6:]


kind, payload = int(sys.argv[1]), bytes.fromhex(sys.argv[2])
delay = float(sys.argv[3]) if len(sys.argv) > 3 else 0
rate = int(sys.argv[4]) if len(sys.argv) > 4 else 0
sock = socket.socket()
# A small window, so a long reply backs up in Hutch.
sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
sock.connect(("127.0.0.1", 7420))
sock.sendall(frame(6, struct.pack(">I", 4) + b"test"))
read_payload(sock)
sock.sendall(frame(kind, payload))
time.sleep(delay)
reply = read_payload(sock, rate)
print(reply[0], len(reply))
# The connection must survive whatever was sent.
sock.sendall(frame(2, b""))
if read_payload(sock)[0] != 0:
    sys.exit("ping failed")
