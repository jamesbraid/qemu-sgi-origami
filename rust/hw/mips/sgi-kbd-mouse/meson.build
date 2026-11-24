# SPDX-License-Identifier: BSD-3-Clause
_sgi_kbd_mouse_rs = cargo_ws.package('sgi-kbd-mouse').library()

rust_devices_ss.add(when: 'CONFIG_SGI_KBD_MOUSE', if_true: [declare_dependency(
  link_whole: [_sgi_kbd_mouse_rs],
  variables: {'crate': 'sgi_kbd_mouse'},
)])

rust.test('sgi-kbd-mouse-rust-tests', _sgi_kbd_mouse_rs,
          suite: ['unit', 'rust', 'sgi-unit'])
