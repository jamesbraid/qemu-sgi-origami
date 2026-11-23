# SPDX-License-Identifier: BSD-3-Clause
_libsgi_lg1_rs = cargo_ws.package('sgi-lg1').library()

rust_devices_ss.add(when: 'CONFIG_X_SGI_LG1_RUST', if_true: [declare_dependency(
  link_whole: [_libsgi_lg1_rs],
  variables: {'crate': 'sgi_lg1'},
)])
