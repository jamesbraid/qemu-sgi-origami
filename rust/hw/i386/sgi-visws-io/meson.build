# SPDX-License-Identifier: BSD-3-Clause
_libsgi_visws_io_rs = cargo_ws.package('sgi_visws_io').library()

rust_devices_ss.add(when: 'CONFIG_SGI_VISWS_IO', if_true: [declare_dependency(
  link_whole: [_libsgi_visws_io_rs],
  variables: {'crate': 'sgi_visws_io'},
)])

rust.test('sgi-visws-io-rust-tests', _libsgi_visws_io_rs,
          suite: ['unit', 'rust', 'sgi-unit'])
