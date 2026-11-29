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

    def read_xml(self, name):
        text, offset = '', 0
        while True:
            reply = self.call(f'qXfer:features:read:{name}:{offset:x},400')
            text += reply[1:]
            offset += len(reply) - 1
            if reply[0] == 'l':
                return text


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

    def check_description(self, rsp, width):
        self.assertIn('qXfer:features:read+', rsp.call('qSupported'))
        names = {}
        features = []
        target = rsp.read_xml('target.xml')
        for href in re.findall(r'<xi:include href="([^"]+)"', target):
            feature = ET.fromstring(rsp.read_xml(href))
            features.append(feature.get('name'))
            for reg in feature.iter('reg'):
                self.assertEqual(int(reg.get('bitsize')), width)
                names[reg.get('name')] = int(reg.get('regnum'))
        self.assertEqual(features, ['org.gnu.gdb.mips.cpu',
                                    'org.gnu.gdb.mips.cp0',
                                    'org.gnu.gdb.mips.fpu'])
        self.assertEqual(sorted(names.values()), list(range(72)))
        self.assertEqual((names['r4'], names['pc'], names['status'],
                          names['f0'], names['fir']), (4, 34, 35, 38, 71))

        self.assertEqual(len(rsp.call('g')), 72 * width // 4)
        value = '12345678'.rjust(width // 4, '0')
        for name in ('r4', 'lo', 'hi', 'f2'):
            self.assertEqual(rsp.call(f'P{names[name]:x}={value}'), 'OK')
            self.assertEqual(rsp.call(f'p{names[name]:x}'), value)
        return names

    def test_origin200_r10000(self):
        prom = Path(self.scratch_file('prom.bin'))
        with prom.open('wb') as f:
            f.truncate(1 << 20)
        rsp = self.connect('origin200', 'R10000', '-bios', str(prom))
        names = self.check_description(rsp, 64)
        self.assertEqual(rsp.call(f'p{names["pc"]:x}'), 'ffffffffbfc00000')

    def test_malta_24kf(self):
        rsp = self.connect('malta', '24Kf')
        names = self.check_description(rsp, 32)
        self.assertEqual(rsp.call(f'p{names["pc"]:x}'), 'bfc00000')


if __name__ == '__main__':
    QemuSystemTest.main()
