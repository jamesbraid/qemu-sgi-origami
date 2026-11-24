# SPDX-License-Identifier: BSD-3-Clause
_sgi_dev_common_rs = cargo_ws.package('sgi-dev-common').library()
cargo_ws.package('sgi-dev-common').override_dependency(
  declare_dependency(link_with: _sgi_dev_common_rs))

rust.test('rust-sgi-dev-common-tests', _sgi_dev_common_rs,
          suite: ['unit', 'rust', 'sgi-unit'])
