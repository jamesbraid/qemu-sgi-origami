# SPDX-License-Identifier: BSD-3-Clause
_sgi_crime_rs = cargo_ws.package('sgi_crime').library(rust_abi: 'rust')
_sgi_crime_c = cargo_ws.package('sgi_crime').library(rust_abi: 'c')

# The GBE resolver and the CRIME sampler live in one crate; either device
# links it, and a config with both links it once.
_sgi_crime_dep = declare_dependency(
  link_whole: [_sgi_crime_rs],
  variables: {'crate': 'sgi_crime'},
)
rust_devices_ss.add(when: 'CONFIG_SGI_O2_GBE', if_true: [_sgi_crime_dep])
rust_devices_ss.add(when: 'CONFIG_SGI_CRIME', if_true: [_sgi_crime_dep])

sgi_crime_dep = declare_dependency(link_with: _sgi_crime_c)

rust.test('sgi-crime-rust-tests', _sgi_crime_rs,
          suite: ['unit', 'rust', 'sgi-unit'])
