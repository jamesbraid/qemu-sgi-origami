# SPDX-License-Identifier: BSD-3-Clause
_libseeq8003_rs = cargo_ws.package('seeq8003').library()

rust_devices_ss.add(when: 'CONFIG_X_SEEQ8003_RUST', if_true: [declare_dependency(
  link_whole: [_libseeq8003_rs],
  variables: {'crate': 'seeq8003'},
)])
