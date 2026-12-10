# SPDX-License-Identifier: BSD-3-Clause
ia64_ss = ss.source_set()
ia64_ss.add(when: 'CONFIG_SGI_SHUB',
            if_true: files('sgi-shub.c', 'sgi-shub-uart.c',
                           'sgi-sn2-nasid-target.c'))
ia64_ss.add(when: 'CONFIG_SGI_SHUB2', if_true: files('sgi-shub2.c'))
ia64_ss.add(when: 'CONFIG_SGI_TIO', if_true: files('sgi-tio.c'))
ia64_ss.add(when: 'CONFIG_SGI_SN2_NODE',
            if_true: files('sgi-sn2-fabric.c', 'sgi-sn2-node.c'))
# The x-shub1-test, x-shub2-test, x-sn2-node-test, x-nl4-router-test,
# x-nl3-router-test, x-tioca-test and x-tio-test machines and the purge hook
# are qtest fixtures, so they are built with them only.
ia64_ss.add(when: 'CONFIG_ALTIX350_TEST_FIXTURES',
            if_true: files('sgi-shub-test.c', 'sgi-shub2-test.c',
                           'sgi-sn2-node-test.c',
                           'sgi-nl4-router-test.c',
                           'sgi-nl3-router-test.c',
                           '../../tests/qtest/fixtures/ia64-purge-test.c',
                           '../../tests/qtest/fixtures/sgi-ix-brick-test.c',
                           '../../tests/qtest/fixtures/sgi-tio-test-machine.c',
                           '../../tests/qtest/fixtures/sgi-tioca-test-machine.c'))
ia64_ss.add(when: 'CONFIG_SGI_IA64_STORAGE',
            if_true: [files('../mips/sgi/board-tod.c',
                            '../mips/sgi/machine-storage.c',
                            '../mips/sgi/sgi-machines.c'),
                      sgi_machines_embed_c])
ia64_ss.add(when: 'CONFIG_ALTIX350',
            if_true: files('sgi-altix350.c', '../mips/sgi/sn-model-runtime.c'))
ia64_ss.add(when: 'CONFIG_ALTIX330',
            if_true: files('sgi-altix330.c', 'sgi-mptsas1064.c'))
ia64_ss.add(when: 'CONFIG_ALTIX3000', if_true: files('sgi-altix3000.c'))
ia64_ss.add(when: 'CONFIG_ALTIX4700', if_true: files('sgi-altix4700.c'))
# The graphics pipe contract is shared with the MIPS machines.
ia64_ss.add(when: 'CONFIG_PRISM',
            if_true: files('sgi-prism.c', '../mips/sgi/sgi-graphics.c',
                           '../mips/sgi/sgi-graphics-host.c'))
# The network port interface and the cable, shared with the MIPS SN machines
# and built from their tree, as the files above are.
ia64_ss.add(when: 'CONFIG_SGI_NET_PORT',
            if_true: files('../mips/sgi/net-port.c'))
ia64_ss.add(when: 'CONFIG_SGI_NET_CABLE',
            if_true: files('../mips/sgi/net-cable.c'))
hw_arch += {'ia64': ia64_ss}
