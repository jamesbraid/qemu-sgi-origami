# SPDX-License-Identifier: BSD-3-Clause
_sgi_cobalt_engine_rs = cargo_ws.package('sgi_cobalt_engine').library()
cargo_ws.package('sgi_cobalt_engine').override_dependency(
  declare_dependency(link_with: _sgi_cobalt_engine_rs))

rust.test('sgi-cobalt-engine-rust-tests', _sgi_cobalt_engine_rs,
          suite: ['unit', 'rust', 'sgi-unit'])
