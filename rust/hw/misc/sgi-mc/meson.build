# SPDX-License-Identifier: BSD-3-Clause
_libsgi_mc_rs = cargo_ws.package('sgi-mc').library()

rust_devices_ss.add(when: 'CONFIG_X_SGI_MC_RUST', if_true: [declare_dependency(
  link_whole: [_libsgi_mc_rs],
  variables: {'crate': 'sgi_mc'},
)])
