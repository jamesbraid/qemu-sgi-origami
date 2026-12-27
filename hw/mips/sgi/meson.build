# SPDX-License-Identifier: BSD-3-Clause
# SN machine ASIC models and machines
# Consolidated builds for hw/mips/sgi

system_ss.add(when: 'CONFIG_SGI_BOARD_MAC', if_true: files('board-mac.c'))

# The catalogue directory is embedded as C strings, as ui/shader/meson.build
# does for GLSL, and parsed from there at run time.
sgi_machines_embed = find_program('../../../scripts/sgi-machines-embed.py')
sgi_machines_embed_c = custom_target('sgi-machines-embed.c.inc',
    output: 'sgi-machines-embed.c.inc',
    depfile: 'sgi-machines-embed.c.inc.d',
    build_by_default: false,
    command: [sgi_machines_embed, meson.project_source_root(), '@OUTPUT@',
              '--depfile', '@DEPFILE@'])
# sgi-machines.c includes the custom_target's output, so both are added to
# the same mips_ss.add() call: meson adds a custom_target's own output
# directory to the include path of whatever target its result feeds into.
sgi_description = [files('sgi-machines.c', 'sgi-machines-qmp.c',
                         'sgi-compose.c', 'sgi-describe.c',
                         'sn-model-runtime.c', 'machine-selection.c'),
                   sgi_machines_embed_c]
mips_ss.add(when: 'CONFIG_SGI_DESCRIPTION', if_true: sgi_description)
# hw/i386 is set up before this directory, so the Visual Workstations' build
# of the same sources is added from here.
i386_ss.add(when: 'CONFIG_SGI_VISWS', if_true: sgi_description)
mips_ss.add(when: 'CONFIG_SGI_BOARD_CDROM', if_true: files('board-cdrom.c'))
mips_ss.add(when: 'CONFIG_SGI_SCSI_HD_INQUIRY',
            if_true: files('scsi-hd-inquiry.c'))
mips_ss.add(when: 'CONFIG_SGI_CATALOGUE',
            if_true: files('sgi-graphics.c', 'sgi-graphics-host.c',
                           'machine-storage.c', 'sgi-cpu.c'))
