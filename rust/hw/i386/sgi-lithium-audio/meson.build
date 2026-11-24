# SPDX-License-Identifier: BSD-3-Clause
_libsgi_lithium_audio_rs = cargo_ws.package('sgi_lithium_audio').library()

rust_devices_ss.add(when: 'CONFIG_SGI_LITHIUM', if_true: [declare_dependency(
  link_whole: [_libsgi_lithium_audio_rs],
  variables: {'crate': 'sgi_lithium_audio'},
)])

rust.test('sgi-lithium-audio-rust-tests', _libsgi_lithium_audio_rs,
          suite: ['unit', 'rust', 'sgi-unit'])
