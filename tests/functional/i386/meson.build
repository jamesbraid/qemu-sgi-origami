# SPDX-License-Identifier: GPL-2.0-or-later

# The Visual Workstation PROM test runs 60 setenv lines on a loaded host and
# is skipped without VISWS_PROM.
test_i386_timeouts = {
  'visws_prom_setenv' : 900,
}

tests_i386_system_quick = [
  'migration',
]

tests_i386_system_thorough = [
  'replay',
  'tuxrun',
  'visws_prom_setenv',
  'visws_prom_floppy',
]
