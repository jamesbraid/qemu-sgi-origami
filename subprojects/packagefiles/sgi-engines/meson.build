# SPDX-License-Identifier: BSD-3-Clause
# The crates build through cargo from rust/sgi-gpu; this only publishes the C headers.
project('sgi-engines', version: '0.1.0', license: 'BSD-3-Clause')

engines_inc = include_directories(
  'crates/idle-detect/include',
  'crates/sgi-engine/include',
  'crates/sgi-gr2/include',
  'crates/sgi-kona/include',
  'crates/sgi-mgras/include',
  'crates/sgi-odyssey/include')
