# SPDX-License-Identifier: BSD-3-Clause
_libsgi_pic1_rs = cargo_ws.package('sgi-pic1').library()

rust_devices_ss.add(when: 'CONFIG_X_SGI_PIC1_RUST', if_true: [declare_dependency(
  link_whole: [_libsgi_pic1_rs],
  variables: {'crate': 'sgi_pic1'},
)])
