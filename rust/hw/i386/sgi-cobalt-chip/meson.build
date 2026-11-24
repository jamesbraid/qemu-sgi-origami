# SPDX-License-Identifier: BSD-3-Clause
_libsgi_cobalt_chip_rs = cargo_ws.package('sgi-cobalt-chip').library()

rust_devices_ss.add(when: 'CONFIG_X_SGI_COBALT_RUST', if_true: [declare_dependency(
  link_whole: [_libsgi_cobalt_chip_rs],
  variables: {'crate': 'sgi_cobalt_chip'},
)])
