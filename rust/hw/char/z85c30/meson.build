# SPDX-License-Identifier: BSD-3-Clause
_libz85c30_rs = cargo_ws.package('z85c30').library()

rust_devices_ss.add(when: 'CONFIG_X_Z85C30_RUST', if_true: [declare_dependency(
  link_whole: [_libz85c30_rs],
  variables: {'crate': 'z85c30'},
)])
