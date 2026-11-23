# SPDX-License-Identifier: BSD-3-Clause
_libsgi_hpc1_rs = cargo_ws.package('sgi-hpc1').library()

rust_devices_ss.add(when: 'CONFIG_X_SGI_HPC1_RUST', if_true: [declare_dependency(
  link_whole: [_libsgi_hpc1_rs],
  variables: {'crate': 'sgi_hpc1'},
)])
