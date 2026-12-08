#!/usr/bin/env python3
"""Controls a headless game (tools/headless/run.sh start).

  ctl.py 'hmd 0 1.6 0 0 90 0'        one command to the headless OpenVR runtime, prints the reply
  ctl.py - < script.txt              one command per line ('#' comments)
  ctl.py con 'map sp_a1_intro1'      a console command to the game (netcon)

Lines of a script that start with 'con ' go to the console, 'sleep S' waits S seconds.
Exit status 1 if a reply starts with 'err'. Commands: tools/headless/README.md.
"""
import os
import socket
import sys
import time

HOST = '127.0.0.1'
PORT = int(os.environ.get('L4D2VR_HEADLESS_PORT', 29540))
NETCON_PORT = int(os.environ.get('NETCON_PORT', 29541))


class Runtime:
    def __init__(self):
        self.sock = socket.create_connection((HOST, PORT), timeout=150)
        self.buffer = b''

    def send(self, line):
        self.sock.sendall(line.encode() + b'\n')
        while b'\n' not in self.buffer:
            data = self.sock.recv(4096)
            if not data:
                raise ConnectionError('connection closed')
            self.buffer += data
        reply, self.buffer = self.buffer.split(b'\n', 1)
        return reply.decode()


def console(command):
    # The game opens its console port a while after the headless runtime's.
    for attempt in range(60):
        try:
            sock = socket.create_connection((HOST, NETCON_PORT), timeout=10)
            break
        except ConnectionRefusedError:
            time.sleep(1)
    else:
        return 'err console not reachable'
    with sock:
        sock.sendall(command.encode() + b'\n')
        time.sleep(0.3)
    return 'ok'


def run(lines):
    runtime = None
    failed = False
    for line in lines:
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        if line.startswith('con '):
            reply = console(line[4:])
        elif line.startswith('sleep '):
            time.sleep(float(line.split()[1]))
            reply = 'ok'
        else:
            runtime = runtime or Runtime()
            reply = runtime.send(line)
        print(f'{line} -> {reply}' if len(lines) > 1 else reply)
        failed |= reply.startswith('err')
    return 1 if failed else 0


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 1
    if args == ['-']:
        return run(sys.stdin.read().splitlines())
    if args[0] == 'con':
        return run(['con ' + ' '.join(args[1:])])
    return run([' '.join(args)])


if __name__ == '__main__':
    sys.exit(main())
