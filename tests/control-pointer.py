"""Pointer driver for IOC_CONTROL_POINTER=1 python3 -B tests/broadway.py build/m8-control/test-control."""

import os
import socket
import struct
import sys
from select import select


# Speak GTK 4 Broadway's binary input protocol only to the isolated test display.
# Each pointer test runs on a fresh display and targets the first surface (ID 1).
def send(op, *args):
    payload = struct.pack(f'>{3 + len(args)}I', op, 0, timestamp, *args)
    mask = os.urandom(4)
    data = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
    client.sendall(bytes((0x82, 0x80 | len(data))) + mask + data)


with socket.socket(socket.AF_UNIX) as client:
    client.settimeout(5)
    client.connect(os.path.join(os.environ['XDG_RUNTIME_DIR'], 'web.socket'))
    client.sendall(b'GET /socket HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\n'
                   b'Connection: Upgrade\r\nSec-WebSocket-Protocol: broadway\r\n'
                   b'Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n')
    with client.makefile('rb') as response:
        if not response.readline().startswith(b'HTTP/1.1 101 '):
            raise RuntimeError('Broadway WebSocket upgrade failed')
    for i, line in enumerate(sys.stdin):
        action, x, y, *args = line.split()
        timestamp = 1000 + 50 * i
        pos = (1, 1, int(x), int(y), int(x), int(y))
        if i == 0:
            send(0, *pos, 0, 0)  # Enter
        if action == 'click':
            state = int(args[0])
            send(2, *pos, state)
            send(3, *pos, state, 1)
            send(4, *pos, state | 256, 1)
        elif action in ('up', 'down'):
            state = int(args[0]) if args else 0
            send(2, *pos, state)
            send(6, *pos, state, int(action == 'down'))  # BROADWAY_EVENT_SCROLL
        elif len(action) == 1:
            send(7, ord(action), int(args[0]))
            send(8, ord(action), int(args[0]))
            continue
        elif action == 'move':
            send(2, *pos, 256)  # GDK_BUTTON1_MASK
        elif action == 'press':
            send(3, *pos, 256, 1)
        elif action == 'release':
            send(4, *pos, 0, 1)
        else:
            raise ValueError(action)
        # Flush compressed motion and acknowledge dispatch with a VoidSymbol key-up.
        send(8, 0xffffff, 0)
    # Drain pending drawing commands before disconnecting.
    while select([client], [], [], 0)[0] and client.recv(65536):
        pass
