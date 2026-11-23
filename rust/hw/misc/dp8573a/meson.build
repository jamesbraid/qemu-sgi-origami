# SPDX-License-Identifier: BSD-3-Clause
_libdp8573a_rs = cargo_ws.package('dp8573a').library()

rust_devices_ss.add(when: 'CONFIG_X_DP8573A_RUST', if_true: [declare_dependency(
  link_whole: [_libdp8573a_rs],
  variables: {'crate': 'dp8573a'},
)])
