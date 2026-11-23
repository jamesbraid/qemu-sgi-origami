# SPDX-License-Identifier: BSD-3-Clause
_libsgi_arsenic_rs = cargo_ws.package('sgi_arsenic').library()

rust_devices_ss.add(when: 'CONFIG_SGI_ARSENIC', if_true: [declare_dependency(
  link_whole: [_libsgi_arsenic_rs],
  variables: {'crate': 'sgi_arsenic'},
)])

rust.test('sgi-arsenic-rust-tests', _libsgi_arsenic_rs,
          suite: ['unit', 'rust', 'sgi-unit'])
