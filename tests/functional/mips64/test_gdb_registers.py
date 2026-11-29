#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause

"""Talk to the MIPS gdbstub over the remote serial protocol."""

import re
import socket
import time
from pathlib import Path
import xml.etree.ElementTree as ET

from qemu_test import QemuSystemTest


class Rsp:
    """The few remote serial protocol exchanges the test needs."""

    def __init__(self, path):
        for _ in range(100):
            try:
                self.sock = socket.socket(socket.AF_UNIX)
                self.sock.connect(path)
                break
            except OSError:
                self.sock.close()
                time.sleep(0.1)
        else:
            raise TimeoutError(f'no gdbstub at {path}')
        self.sock.settimeout(30)

    def call(self, payload):
        total = sum(payload.encode()) & 0xff
        self.sock.sendall(f'${payload}#{total:02x}'.encode())
        data = b''
        while not re.search(rb'\$[^#]*#..', data):
            data += self.sock.recv(65536)
        self.sock.sendall(b'+')
        return re.search(rb'\$([^#]*)#', data).group(1).decode()


class MipsGdbRegisters(QemuSystemTest):
    def connect(self, machine, cpu, *extra):
        sock = str(Path(self.socket_dir().name, 'gdb.sock'))
        self.set_machine(machine)
        self.vm.add_args('-cpu', cpu, '-S', '-display', 'none', *extra,
                         '-gdb', f'unix:path={sock},server=on,wait=off')
        self.vm.launch()
        return Rsp(sock)

    def test_32bit_cpu_register_write(self):
        # A 32-bit CPU on the 64-bit target takes four-byte register writes.
        rsp = self.connect('malta', '24Kf')
        self.assertEqual(rsp.call('P4=12345678'), 'OK')
        self.assertEqual(rsp.call('p4'), '12345678')


if __name__ == '__main__':
    QemuSystemTest.main()
