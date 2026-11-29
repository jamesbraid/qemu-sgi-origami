# SPDX-License-Identifier: GPL-2.0-or-later
#
# Copyright 2018, 2024 Red Hat, Inc.
#
# Original Author (Avocado-based tests):
#  Cleber Rosa <crosa@redhat.com>
#
# Adaption for standalone version:
#  Thomas Huth <thuth@redhat.com>
#
# This work is licensed under the terms of the GNU GPL, version 2 or
# later.  See the COPYING file in the top-level directory.
'''
Functions related to the configuration of the tests and of the host system
'''

import json
import os
from pathlib import Path
import platform


def _source_dir():
    # Determine top-level directory of the QEMU sources
    return Path(__file__).parent.parent.parent.parent

def _build_dir():
    root = os.getenv('MESON_BUILD_ROOT')
    if root is not None:
        return Path(root)

    raise RuntimeError("Missing MESON_BUILD_ROOT environment variable. " +
                       "Please use the '<BUILD-DIR>/run' script if invoking " +
                       "directly instead of via make/meson")

BUILD_DIR = _build_dir()

def build_flavor(binary):
    '''Name the optimization and debug_tcg that meson recorded for @binary.'''
    try:
        info = (Path(binary).resolve().parent / 'meson-info' /
                'intro-buildoptions.json')
        options = {item['name']: item['value']
                   for item in json.loads(info.read_text())}
    except (OSError, ValueError, KeyError, TypeError):
        return f"build options unknown (no readable record beside {binary})"
    if 'optimization' not in options:
        return f"build options unknown ({info} lacks optimization)"
    optimization = str(options['optimization'])
    flavor = (f"optimization={optimization} "
              f"debug_tcg={'on' if options.get('debug_tcg') else 'off'}")
    if optimization == '0':
        flavor += ' (unoptimised: not for timing measurements)'
    return flavor

def dso_suffix():
    '''Return the dynamic libraries suffix for the current platform'''

    if platform.system() == "Darwin":
        return "dylib"

    if platform.system() == "Windows":
        return "dll"

    return "so"
