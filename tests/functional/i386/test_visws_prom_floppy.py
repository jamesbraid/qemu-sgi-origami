#!/usr/bin/env python3
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The Visual Workstation PROM lists a FAT floppy

"""The PROM's READ ID waits for bit 7 of floppy status register A, which
the Super I/O answers from the controller's interrupt. Without it the PROM
read the result 2.6 ms into the controller's 20 ms and printed `IO error`.

QEMU_TEST_VISWS_PROM names the 512 KiB flash image (a PROM update image
loses its 512-byte header first). The test skips without it.
"""

import os
import re
import socket
import struct
import time

from qemu_test import QemuSystemTest, skipIfMissingEnv

PROM_UPDATE_SIZE = 524800
HEADER = 512
SECTOR = 512


def fat12_floppy(name, data):
    """A 1.44 MB FAT12 image holding one file in the root directory."""
    img = bytearray(2880 * SECTOR)
    boot = struct.pack('<3s8sHBHBHHBHHHIIBBBI11s8s', b'\xeb\x3c\x90',
                       b'MSDOS5.0', SECTOR, 1, 1, 2, 224, 2880, 0xf0, 9, 18,
                       2, 0, 0, 0, 0, 0x29, 0x12345678, b'NO NAME    ',
                       b'FAT12   ')
    img[:len(boot)] = boot
    img[510:512] = b'\x55\xaa'
    for fat in (1, 10):
        img[fat * SECTOR:fat * SECTOR + 5] = b'\xf0\xff\xff\xff\x0f'
    entry = struct.pack('<8s3sBxxHHHHHHHI', name[:8].ljust(8).encode(),
                        name[9:].ljust(3).encode(), 0x20, 0, 0x21, 0x21, 0,
                        0, 0x21, 2, len(data))
    img[19 * SECTOR:19 * SECTOR + len(entry)] = entry
    img[33 * SECTOR:33 * SECTOR + len(data)] = data
    return bytes(img)


class Prom:
    """Type into the PROM's serial console a key at a time, as it needs."""

    def __init__(self, sock):
        self.sock = sock
        self.sock.settimeout(0.5)
        self.buf = ''

    def read(self, secs):
        end = time.time() + secs
        while time.time() < end:
            try:
                data = self.sock.recv(4096)
            except socket.timeout:
                continue
            if not data:
                break
            self.buf += data.decode('latin1')

    def wait(self, pattern, secs, since=0):
        end = time.time() + secs
        while time.time() < end:
            self.read(0.3)
            if re.search(pattern, self.buf[since:]):
                return True
        return False

    def send(self, text):
        for c in text:
            self.sock.send(c.encode())
            time.sleep(0.05)


class ViswsPromFloppy(QemuSystemTest):

    timeout = 600

    def dir_floppy(self, machine):
        self.set_machine(machine)
        with open(os.environ['QEMU_TEST_VISWS_PROM'], 'rb') as f:
            flash = f.read()
        if len(flash) == PROM_UPDATE_SIZE:
            flash = flash[HEADER:]
        bios = self.scratch_file('flash.bin')
        floppy = self.scratch_file('floppy.img')
        with open(bios, 'wb') as f:
            f.write(flash)
        with open(floppy, 'wb') as f:
            f.write(fat12_floppy('HOST.TXT', b'hello\n'))
        self.vm.set_console()
        self.vm.add_args('-smp', '1', '-nodefaults', '-display', 'none',
                         '-bios', bios, '-drive',
                         f'if=floppy,index=0,file={floppy},format=raw')
        self.vm.launch()
        prom = Prom(self.vm.console_socket)
        self.assertTrue(prom.wait('esc key to continue', 120))
        prom.send('\x1b')
        self.assertTrue(prom.wait('Press Esc key to stop|press any key to '
                                  'return', 120))
        prom.send('\x1b')
        self.assertTrue(prom.wait(r'Option\?', 120))
        prom.send('5\r')
        prompt = r'(320|540) =>\s*$'
        self.assertTrue(prom.wait(prompt, 120))
        start = len(prom.buf)
        prom.send('dir fd(0)\\\r')
        self.assertTrue(prom.wait(prompt, 120, since=start + 1))
        listing = prom.buf[start:]
        self.log.debug('dir listing: %r', listing)
        self.assertNotIn('IO error', listing)
        self.assertIn('HOST.TXT', listing)

    @skipIfMissingEnv('QEMU_TEST_VISWS_PROM')
    def test_visws320(self):
        self.dir_floppy('visws320')

    @skipIfMissingEnv('QEMU_TEST_VISWS_PROM')
    def test_visws540(self):
        self.dir_floppy('visws540')


if __name__ == '__main__':
    QemuSystemTest.main()
