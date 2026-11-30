#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 James Braid

"""A gdb watchpoint stops the R3000A on a cached data reference."""

import re
import socket
import struct
import time
from pathlib import Path

from qemu_test import QemuSystemTest


def lui(rt, imm):
    return 0x3c000000 | rt << 16 | imm


def ori(rt, rs, imm):
    return 0x34000000 | rs << 21 | rt << 16 | imm


def mem(op, rt, base, offset=0):
    return op << 26 | base << 21 | rt << 16 | offset


T0, T1, T2 = 8, 9, 10
SW, LW = 0x2b, 0x23
NOP = 0
MTC0_T0 = 0x40800000 | T0 << 16
TLBWI = 0x42000002
SPIN = [0x1000ffff, NOP]


def program():
    """A kseg0 store and a load of the next word, then a mapped page's."""
    code = [lui(T0, 0x8010), ori(T1, 0, 0x1234),
            mem(SW, T1, T0), mem(LW, T2, T0, 4), NOP]
    code += [lui(T0, 0x40), MTC0_T0 | 10 << 11,
             lui(T0, 0x10), ori(T0, T0, 0x700), MTC0_T0 | 2 << 11,
             ori(T0, 0, 0x800), MTC0_T0, NOP, TLBWI, NOP]
    code += [lui(T0, 0x40), mem(SW, T1, T0), mem(LW, T2, T0, 4), NOP]
    code += SPIN
    image = bytearray(0x2000)
    jump = 0x08000000 | (0xbfc00040 & 0x0fffffff) >> 2
    struct.pack_into('>I', image, 0, jump)
    for n, word in enumerate(code):
        struct.pack_into('>I', image, 0x40 + 4 * n, word)
    return bytes(image)


class Rsp:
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


class R3000Watchpoint(QemuSystemTest):
    def test_cached_references(self):
        bios = Path(self.scratch_file('r3000.bin'))
        bios.write_bytes(program())
        sock = str(Path(self.socket_dir().name, 'gdb.sock'))
        self.set_machine('malta')
        self.vm.add_args('-cpu', 'R3000A', '-bios', str(bios), '-S',
                         '-nic', 'none', '-display', 'none',
                         '-gdb', f'unix:path={sock},server=on,wait=off')
        self.vm.launch()
        rsp = Rsp(sock)
        # The store is to the first word, the load from the second.
        for base in (0xffffffff80100000, 0x400000):
            self.assertEqual(rsp.call(f'Z2,{base:x},4'), 'OK')
            self.assertEqual(rsp.call(f'Z3,{base + 4:x},4'), 'OK')
        for kind, z, addr in (('watch', 2, 0xffffffff80100000),
                              ('rwatch', 3, 0xffffffff80100004),
                              ('watch', 2, 0x400000),
                              ('rwatch', 3, 0x400004)):
            self.assertIn(f';{kind}:{addr:x};', rsp.call('c'))
            self.assertEqual(rsp.call(f'z{z},{addr:x},4'), 'OK')


if __name__ == '__main__':
    QemuSystemTest.main()
