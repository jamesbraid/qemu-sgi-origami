# SPDX-License-Identifier: BSD-3-Clause
_sgi_cobalt_engine_rs = cargo_ws.package('sgi_cobalt_engine').library()

rust_devices_ss.add(when: 'CONFIG_SGI_COBALT_ENGINE', if_true: [declare_dependency(
  link_whole: [_sgi_cobalt_engine_rs],
  variables: {'crate': 'sgi_cobalt_engine'},
)])

rust.test('sgi-cobalt-engine-rust-tests', _sgi_cobalt_engine_rs,
          suite: ['unit', 'rust', 'sgi-unit'])
