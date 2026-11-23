# SPDX-License-Identifier: BSD-3-Clause
_libsgi_int2_rs = cargo_ws.package('sgi-int2').library()

rust_devices_ss.add(when: 'CONFIG_X_SGI_INT2_RUST', if_true: [declare_dependency(
  link_whole: [_libsgi_int2_rs],
  variables: {'crate': 'sgi_int2'},
)])
