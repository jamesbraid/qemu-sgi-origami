# SPDX-License-Identifier: BSD-3-Clause
_sgi_lg1_engine_rs = cargo_ws.package('sgi-lg1-engine').library()
cargo_ws.package('sgi-lg1-engine').override_dependency(
  declare_dependency(link_with: _sgi_lg1_engine_rs))

rust.test('rust-sgi-lg1-engine-tests', _sgi_lg1_engine_rs,
          suite: ['unit', 'rust'])
