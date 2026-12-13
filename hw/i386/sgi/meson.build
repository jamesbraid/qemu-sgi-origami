# SPDX-License-Identifier: BSD-3-Clause
i386_ss.add(when: 'CONFIG_SGI_ARSENIC',
            if_true: [files('sgi-arsenic.c'), sgi_gpu_dep])
i386_ss.add(when: 'CONFIG_SGI_COBALT_ENGINE',
            if_true: [files('sgi-cobalt-engine.c'), sgi_gpu_dep])
i386_ss.add(when: 'CONFIG_SGI_COBALT_TEST_FIXTURE',
            if_true: files('sgi-cobalt-test.c'))
i386_ss.add(when: 'CONFIG_SGI_LITHIUM',
            if_true: files('sgi-lithium.c', 'sgi-lithium-audio.c'))
i386_ss.add(when: 'CONFIG_SGI_LITHIUM_TEST_FIXTURE',
            if_true: files('sgi-lithium-test.c'))
i386_ss.add(when: 'CONFIG_SGI_VISWS_IO', if_true: files('sgi-video-io.c', 'sgi-jack.c', 'sgi-ieee1394.c'))
i386_ss.add(when: 'CONFIG_PC87307', if_true: files('pc87307.c'))
i386_ss.add(when: 'CONFIG_PC87307_TEST_FIXTURE',
            if_true: files('pc87307-test.c'))
i386_ss.add(when: 'CONFIG_SGI_PIIX4', if_true: files('sgi-piix4.c'))
i386_ss.add(when: 'CONFIG_SGI_PIIX4_TEST_FIXTURE',
            if_true: files('sgi-piix4-test.c'))
i386_ss.add(when: 'CONFIG_SGI_VISWS',
            if_true: files('visws.c', 'visws-io-trace.c', 'sgi-i82557.c',
                         'sgi-visws-flash.c', 'visws-tpr.c'))
