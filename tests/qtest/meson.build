slow_qtests = {
  'ahci-test': 150,
  'aspeed_smc-test': 360,
  'bios-tables-test' : 910,
  'cdrom-test' : 610,
  'device-introspect-test' : 720,
  'ide-test' : 120,
  'migration-test' : 480,
  'npcm7xx_pwm-test': 300,
  'npcm7xx_watchdog_timer-test': 120,
  'qmp-cmd-test' : 120,
  'qom-test' : 900,
  'stm32l4x5_usart-test' : 600,
  'test-hmp' : 240,
  'pxe-test': 610,
  'prom-env-test': 360,
  'boot-serial-test': 360,
  'qos-test': 250,
  'vmgenid-test': 610,
  # SGI qtests: three times the longest of six four-process thorough runs
  # on a 32-thread workstation at load average 25 to 290, counting a run
  # killed at its budget as that long, 2026-10-05. Tests that fit three
  # times inside the 60s default have no entry.
  'bcm570x-test': 180,
  'octane-mgras-test': 440,
  # Three times the slowest llvmpipe run (110 s) at load average 200 to 240.
  'ati-r300-test': 330,
  # The fpga-load case sends the page's whole load sequence for all eight
  # FPGAs: about 4.5 million register accesses, one qtest round trip each,
  # of which the GIF's 1.4 million clock pairs are 2.9 million stores. 32 s
  # alone, but 245 s at load 200 (243 s of it system time in the socket
  # round trips) and killed at 180 s in merge-queue run 18987. Three times
  # the loaded figure.
  'octane-xt-digvid-test': 750,
  'sgi-xt-hdio-test': 750,      # the same load sequence, a little shorter
  # The whole-frame cases compare and checksum 100 frames. The slowest
  # alone took 21 s, and the file overran the 60 s default, at load 140 on
  # a 224-thread workstation, 2026-11-14. The 1080 cases made the file 76 s,
  # 2026-11-27; five times the default.
  'octane-xt-digvid-video-test': 300,
  'octane-test': 500,
  # psitech-rad4-test's 92 cases, with the RAD4 DMA engine's, took 94.5s
  # under debug_tcg at load 145 on 32 threads, 2026-10-05; three times that.
  'psitech-rad4-test': 300,
  # sgi-graphics-pipes-test starts a fresh QEMU for nearly every case, as
  # sgi-heads-test before it did, whose 20 subtests took 65-70s at load
  # 100-150 on 32 threads, 2026-10-23, and overran the default.
  # 130.7 s in a four-process run of the queue's second qtest share, in the
  # CI container, 2026-11-10; three times that, rounded up.
  'sgi-graphics-pipes-test': 420,
  'sgi-odyssey-lend-test': 180,
  # By name the whole binary took 355 s on llvmpipe at load 270, 2026-12-26.
  # Group budgets: three times a parallel run's 134 s and 154 s; 120 for the rest.
  'sgi-cobalt-engine-test': 1100,
  'sgi-cobalt-engine-test-engine': 120,
  'sgi-cobalt-engine-test-smp2': 120,
  'sgi-cobalt-engine-test-kvm': 120,
  'sgi-cobalt-engine-test-gpu': 420,
  'sgi-cobalt-engine-test-gpu-scenario': 480,
  'sgi-visws-lend-test': 180,
  # Three times a parallel run at load 200 to 300 on 224 threads. Group keys
  # only, so aic7880-test stays in the quick suite.
  'aic7880-test-core1': 390,
  'aic7880-test-core2': 480,
  'aic7880-test-manual': 300,
  'aic7880-test-bus': 400,
  'aic7880-test-data': 360,
  'sgi-kona-lend-test': 400,
  # On a software Vulkan device with a cold shader cache the first compose
  # compiles for 60-90 s; CI ran the file to 180 s at load, 2026-11-26.
  'sgi-mgras-lend-test': 300,
  # sgi-catalogue-launch-test builds every described configuration, and each
  # topology that takes a pipe once more with one. It ran 196 cases in 300 s
  # at a loaded host, 2026-11-08, 252 in 513 s at one, 2026-11-25, and 260 in
  # 833 s at one, 2026-11-27; twice that.
  'sgi-catalogue-launch-test': 1700,
  # A thorough run took 262 s at load 145, and is estimated at 643 s in CI,
  # where libqtest reads replies slowly, 2026-12-26; about twice that.
  'sgi-machine-describe-test': 1300,
  # Three times its slowest CI full-run duration.
  'sgi-crime-mte-test': 690,
  # Its 27 cases each start a Malta machine. Three times its slowest CI
  # full-run duration.
  'r5000-cpu-test': 370,
  # 93 cases; three times its slowest CI full-run duration.
  'sgi-mace-eth-test': 420,
  # 43.1 s in a CI run of the queue's first share, against the 60 s default.
  'sgi-l1-pbay-test': 150,
  # 59 s run directly, at the 60 s default under load; about twice that.
  'sgi-l1-cxbrick-test': 120,
  # Three times the slowest CI full-run duration of each.
  'display-shm-machine-test': 170,
  'octane-pci-boards-test': 130,
  'octane-restart-le-test': 120,
  'octane-smp-test': 120,
  'r10000-identity-test': 160,
  'sgi-display-shm-test': 150,
  'sgi-machine-init-test': 130,
  'sn-node-population-test': 110,
  # 50 cases, each starting a machine; three times its slowest CI kill.
  'sn0-r10k-test': 280,
  # Group budgets: three times the slowest CI full-run duration of each.
  'sgi-crime-legacy-test-ecc-controls': 120,
  'sgi-crime-legacy-test-renderer': 250,
  'sgi-crime-legacy-test-state-profile': 120,
  'sgi-crime-mte-test-base': 190,
  # The whole binary, run by name: 519 to 661 s at load average 125 to 300,
  # 2026-11-24, against the 60 s default; three times that, rounded up.
  'sgi-crime-legacy-test': 1800,
  # 74 cases: 65.9 s at load average 345, 2026-11-24, and the 60 s default
  # killed it at case 69; three times that, rounded up.
  'sgi-gbe-test': 200,
  # Alone it took 55.6 s at load average 118, 2026-10-24 (11 s on a quiet
  # host), and overran the default in full runs; three times the loaded
  # figure, rounded up.
  'sgi-heart-test': 180,
  # 36 cases, each starting an emulator: 7 to 12 CPU-seconds, 82 to 145 s at
  # load average 440, and killed at the default in 8 of 20 CI full runs.
  'sgi-hal1-test': 300,
  # Three times the slowest of 37 queue full runs, 23 to 25 December,
  # rounded up; sgi-gr2-test was killed at 60 s in 3, so counts as 60.
  'sgi-gr2-test': 180,
  'sn0-origin2000-kona-test': 160,
  'sn1-pi-polled-read-test': 140,
  'sgi-hpc1-test': 140,
  'sgi-kbd-mouse-test': 100,
  # 16 of its 20 cases took 60 s beside other suites at load near 400.
  'sgi-idle-detect-test': 240,
  # 24 to 87 s at load average 160 to 390 (about 7 s in CI), 2026-12-12; three
  # times the slowest, rounded up.
  'octane-vpro-test': 270,
  # 24 to 92 s at load average 170 to 390 (5 to 7 s in CI), 2026-12-12; three
  # times the slowest, rounded up.
  'sgi-dm8-test': 280,
  # CI run 13888 exhausted the 60s default at 41/54 cases; a two-suite retry
  # passed all 54 in 25.76s. Keep three times the exhausted CI deadline.
  'sgi-ioc4-test': 180,
  'sgi-ioc3-eth-test': 500,
  # 45.6 s alone at load average 118, 2026-10-24 (30 s on a quiet host);
  # three times the loaded figure, rounded up.
  'sgi-machine-storage-test': 150,
  # 153 cases, each starting its own emulator, the 25 exact ones included:
  # 342 s at load average 330 with the three modes below beside it, and
  # those 438-440 s (2026-11-23); three times each figure, rounded up.
  'sgi-sonic-hdsp-test': 1030,
  'sgi-sonic-hdsp-test-jit': 1320,
  'sgi-sonic-hdsp-test-exact': 1320,
  'sgi-sonic-hdsp-test-exact-workers': 1320,
  'sgi-sonic-usp-test-jit': 300,
  'sgi-mgras-board-test': 670,
  'sgi-mgras-migration-test': 150,
  # About 250 s with the Origin 3000 cases, up to 335 s on a loaded host;
  # 174 s when every QEMU start parsed the whole catalogue, at load 30 to
  # 47, 2026-11-25.
  'sgi-migration-roundtrip-test': 1000,
  # Both were killed at the 60 s default in loaded CI full runs, 2026-11-20,
  # with the DMA group at 54 s in another; twice the default.
  # Killed again at 120 s in runs 20870, 21544 and 21558 (60 runs passed in
  # 24 to 110 s); three times that.
  'sgi-o2-rom-test': 360,
  # The DMA group was then killed at 120 s in merge-queue runs 21079 and
  # 21313 (47 runs passed in 14 to 112 s); three times that.
  'sgi-o2-test-dma': 360,
  # All but memory were killed at 60 s in loaded CI full runs, 2026-11-21 and
  # 22. Three times the slowest of three runs at load 80 to 110: board 99.5 s,
  # memory 55.8 s, storage 59.4 s, galileo 87.4 s, l1-o3k 66.2 s.
  'sgi-o2-test-board': 300,
  'sgi-o2-test-memory': 170,
  # Storage passed in up to 177.1 s (run 21292); three times that, rounded.
  'sgi-o2-test-storage': 540,
  'galileo-test': 270,
  'sgi-l1-o3k-test': 200,
  'sgi-pci-expansion-ni-test': 2050,
  # The expanded PIC suite passed in 86s locally; CI reached 80/85 at 60s.
  'sgi-pic-test': 300,
  # Killed at the 60 s default on loaded hosts; three times that.
  'sgi-prism-test': 180,
  # Two full-machine migration cases used 43 s of the 60 s default in CI;
  # the 27-case router binary had completed only 12 cases at that limit.
  'sgi-sn1-router-test': 300,
  'sgi-replay-test': 330,
  # It starts every described topology at its largest configuration, and
  # then nine of them twice more for the per-guest serial. 175.85s alone on
  # a quiet host; budget three times that, rounded up. The earlier figure
  # of 64.77s was before the serial cases.
  'sgi-identity-props-test': 300,
  # 49 s alone at load average 120 against the 60 s default: three times that.
  'ia64-cpu-test': 150,
  # 57 to 116 s at load average 120 to 260 against the 60 s default: three
  # times the slowest.
  'sgi-altix350-test': 360,
  # 33 s alone, 104 s at load average 300 with three tests running; three
  # times that, rounded up.
  'sgi-altix3000-test': 330,
  # The two file-backed reset cases zero 2 GiB each: 24 to 44 s in a loaded run
  # against the 60 s default.
  'sgi-altix330-test': 180,
  # 91 to 140 s at load average 290, killed at the 60 s default; 12 to 65 s at
  # load average 130 to 180 here, 2026-12-30. About twice the slowest.
  'sgi-shub-test': 300,
  'sgi-shub2-test': 300,
  'sgi-sn2-node-test': 300,
  'sgi-altix4700-test': 300,
  # The 16-module layouts take 90 to 240 s each at load average 200: the
  # sum of the cases, rounded up.
  'sgi-altix350-multimodule-test': 900,
  # 256.6 s in a four-process run of the queue's third qtest share, in the
  # CI container, 2026-11-10; three times that, rounded up. The thorough
  # speed also builds the 256 to 512 processor machines: 565 s and 888 s on
  # loaded hosts, 2026-11-25 and 2026-11-27; about twice the larger.
  'sgi-synthetic-serial-test': 1700,
  # Routed cases expand the builder suite beyond its previous budget. It
  # took 464 s at the thorough speed on a loaded host, 2026-11-25, and 676 s
  # on a CI builder in a full run, 2026-11-26. Launches of 37 or more nodes
  # skip on a 16 GiB host (HOST_MEMORY in docs/devel/testing/sgi.rst), so this
  # budget and the one above are not spent there.
  'sn-builder-test': 1650,
  'sn0-address-map-test': 110,
  'sn0-bridge-identity-test': 80,
  'sn0-bridge-test': 290,
  'sn0-ds1685-test': 450,
  'sn0-fabric-test': 460,
  'sn0-ioc3-parallel-test': 370,
  'sn0-ioc3-test': 550,
  'sn0-isp12160-test': 250,
  'sn0-menet-test': 150,
  'sn0-migration-test': 190,
  'sn0-module-management-test': 500,
  'sn0-module-domain-test': 600,
  'sn0-mscsi-test': 130,
  'sn0-mttcg-test': 390,
  'sn0-origin2000-kona-bringup-test': 230,
  'sn0-origin2000-kona-config-test': 120,
  # Three times its slowest CI full-run duration.
  'sn0-origin2000-kona-context-test': 760,
  # The compose tests wait out held composes in wall time: 37 s alone at
  # load average 200, and over 60 s on a CI runner; 120 keeps three times that.
  'sn0-origin2000-kona-gvo-test': 120,
  # 376.6 s alone at load average 94, 2026-10-24 (302 s on a quiet host);
  # three times the loaded figure, rounded up.
  'sn0-origin2000-kona-pixel-test': 1140,
  # Nine cases, each starting a machine; three times its slowest CI kill.
  'sn0-origin2000-pflash-test': 250,
  'sn0-origin2000-test': 430,
  'sn0-pci-carrier-test': 70,
  'sn0-pci-shoehorn-test': 100,
  'sn0-qlogic-isp-test': 80,
  'sn0-qtest-cpu-test': 240,
  'sn0-r10k-perf-migration-test': 110,
  # Router and L1 start a machine per case; bedrock-flash programs a flash
  # part word by word. Their time follows the builder. 3x the longest of
  # the 15 merge-queue full-suite runs 44454 to 45080: 243 s, 75 s and 58 s.
  'sn0-router-test': 730,
  'sn0-tigon-test': 320,
  # Routed RAM boundary and MTTCG cases start multiple machines.
  'sn1-address-map-test': 1800,
  'sn1-bedrock-flash-test': 175,
  'sn1-bedrock-md-test': 160,
  'sn1-cross-node-test': 600,
  'sn1-option-tigon-test': 600,
  'sn1-directory-state-test': 160,
  'sn1-fuel-test': 250,
  'sn1-io8-scsi-test': 160,
  # CI run 13888 exhausted 225s at 122/129 cases; a two-suite retry passed
  # all 129 in 188.13s. Keep three times the exhausted CI deadline.
  'sn1-l1-test': 675,
  # About three times its slowest full eight-process VPro run: 42-130 s,
  # and one that passed 100 s and was stopped.
  'sn1-odyssey-query-test': 400,
  # The whole binary, which only a named run uses: its groups below are
  # what the qtest suites run.
  'sn1-odyssey-test': 3400,
  # sn1-odyssey-test's groups: three times the longest of two four-process
  # thorough runs of all eleven on a 32-thread workstation at load average
  # 155 to 290 and one full run on the builders (actions run 11999),
  # 2026-10-07.
  'sn1-odyssey-test-board': 230,
  'sn1-odyssey-test-fifo': 510,
  # The profile and identity cases, split from board: three times the
  # longest of two four-process thorough runs of every group, 22 s at load
  # average 90 to 105, 2026-10-24.
  'sn1-odyssey-test-profile': 70,
  'sn1-xbridge-chip-test': 190,
  'xframe-test': 160,
  # Not yet re-measured: both run several times slower under meson's
  # MALLOC_PERTURB_ than alone, which is still being investigated.
  'sn0-baseio-test': 1090,
  'sn0-hub-test': 415,
  # Each holds a 120s socket deadline; the budget must outlast it so a
  # stalled socket reports itself rather than a killed binary.
  'sn0-elsc-test': 730,
  'sn0-ioc3-serial-test': 240,
  # Each gives a test subprocess 120s; the budget is that plus three times
  # the longest of five runs (alone, four- and 16-process) on 2026-10-05,
  # so a hung child reports itself rather than a killed binary.
  'ds1742-test': 140,
  'ics1890-test': 160,
  'sn1-pci-expansion-module-test': 140,
  'sn1-xbridge-test': 160,
}

qtests_generic = [
  'cdrom-test',
  'device-introspect-test',
  'machine-none-test',
  'qmp-test',
  'qmp-cmd-test',
  'qom-test',
  'tcg-code-buffer-test',
]
if have_hmp
  qtests_generic += [
    'test-hmp',
  ]
endif
qtests_generic += [
  'qos-test',
  'readconfig-test',
  'netdev-socket',
]
if enable_modules
  qtests_generic += [ 'modules-test' ]
endif
if config_all_devices.has_key('CONFIG_MEMORY_BUFFER_TESTDEV')
  qtests_generic += [ 'memory-buffer-test' ]
endif

qtests_pci = \
  (config_all_devices.has_key('CONFIG_AIC7880_SCSI_PCI') ? ['aic7880-test'] : []) +        \
  (config_all_devices.has_key('CONFIG_VGA') ? ['display-vga-test'] : []) +                  \
  (config_all_devices.has_key('CONFIG_IVSHMEM_DEVICE') ? ['ivshmem-test'] : [])

qtests_cxl = \
  (config_all_devices.has_key('CONFIG_CXL') ? ['cxl-test'] : [])

# FIXME: Get rid of get_option('default_devices') here and check
#        for the availability of the default NICs in the tests
qtests_filter = \
  (get_option('default_devices') and slirp.found() ? ['test-netfilter'] : []) + \
  (get_option('default_devices') and host_os != 'windows' ? ['test-filter-buffer'] : []) + \
  (get_option('default_devices') and host_os != 'windows' ? ['test-filter-mirror'] : []) + \
  (get_option('default_devices') and host_os != 'windows' ? ['test-filter-redirector'] : [])

qtests_i386 = \
  (slirp.found() ? ['pxe-test'] : []) + \
  qtests_filter + \
  (config_all_devices.has_key('CONFIG_ACPI_VMGENID') ? ['vmgenid-test'] : []) +             \
  (config_all_devices.has_key('CONFIG_AHCI_ICH9') and have_tools ? ['ahci-test'] : []) +    \
  (config_all_devices.has_key('CONFIG_AHCI_ICH9') ? ['tco-test'] : []) +                    \
  (config_all_devices.has_key('CONFIG_FDC_ISA') ? ['fdc-test'] : []) +                      \
  (config_all_devices.has_key('CONFIG_I440FX') ? ['fw_cfg-test'] : []) +                    \
  (config_all_devices.has_key('CONFIG_Q35') ? ['e820-test'] : []) +                          \
  (config_all_devices.has_key('CONFIG_FW_CFG_DMA') ? ['vmcoreinfo-test'] : []) +            \
  (config_all_devices.has_key('CONFIG_Q35') ? ['dump-test'] : []) +                         \
  (igvm.found() and
   config_all_devices.has_key('CONFIG_FW_CFG_DMA') ? ['launchupdate-test'] : []) +          \
  (config_all_devices.has_key('CONFIG_I440FX') ? ['i440fx-test'] : []) +                    \
  (config_all_devices.has_key('CONFIG_ATI_R300') and                                        \
   config_all_devices.has_key('CONFIG_I440FX') ? ['ati-r300-pci-test'] : []) +              \
  (config_all_devices.has_key('CONFIG_I440FX') ? ['ide-test'] : []) +                       \
  (config_all_devices.has_key('CONFIG_I440FX') ? ['numa-test'] : []) +                      \
  (config_all_devices.has_key('CONFIG_I440FX') ? ['test-x86-cpuid-compat'] : []) +          \
  (config_all_devices.has_key('CONFIG_ISA_TESTDEV') ? ['endianness-test'] : []) +           \
  ['boot-serial-test'] + \
  (config_all_devices.has_key('CONFIG_PC87307_TEST_FIXTURE') ? ['pc87307-test'] : []) +     \
  (config_all_devices.has_key('CONFIG_SGI_PIIX4_TEST_FIXTURE') ? ['sgi-piix4-test'] : []) +  \
  (config_all_devices.has_key('CONFIG_SGI_COBALT_TEST_FIXTURE') ? ['sgi-cobalt-test'] : []) + \
  (config_all_devices.has_key('CONFIG_ISA_IPMI_KCS') ? ['ipmi-kcs-test'] : []) +            \
  (host_os == 'linux' and                                                                  \
   config_all_devices.has_key('CONFIG_ISA_IPMI_BT') and
   config_all_devices.has_key('CONFIG_IPMI_EXTERN') ? ['ipmi-bt-test'] : []) +              \
  (config_all_devices.has_key('CONFIG_WDT_IB700') ? ['wdt_ib700-test'] : []) +              \
  (config_all_devices.has_key('CONFIG_SGI_LITHIUM') ? ['sgi-lithium-test'] : []) +          \
  (config_all_devices.has_key('CONFIG_SGI_VISWS') ? ['visws-test', 'sgi-arsenic-test', 'sgi-cobalt-engine-test', 'sgi-visws-io-test', 'sgi-visws-io-trace-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_VISWS') and
   config_all_devices.has_key('CONFIG_SGI_RAD1_AUDIO') ? ['sgi-da1100-test'] : []) +         \
  (config_all_devices.has_key('CONFIG_SGI_VISWS') and
   host_os != 'windows' ? ['sgi-visws-lend-test'] : []) +                                    \
  (config_all_devices.has_key('CONFIG_PVPANIC_ISA') ? ['pvpanic-test'] : []) +              \
  (config_all_devices.has_key('CONFIG_PVPANIC_PCI') ? ['pvpanic-pci-test'] : []) +          \
  (config_all_devices.has_key('CONFIG_HDA') ? ['intel-hda-test'] : []) +                    \
  (config_all_devices.has_key('CONFIG_I82801B11') ? ['i82801b11-test'] : []) +             \
  (config_all_devices.has_key('CONFIG_IOH3420') ? ['ioh3420-test'] : []) +                  \
  (config_all_devices.has_key('CONFIG_LPC_ICH9') ? ['lpc-ich9-test'] : []) +              \
  (config_all_devices.has_key('CONFIG_MC146818RTC') ? ['rtc-test'] : []) +                  \
  (config_all_devices.has_key('CONFIG_USB_UHCI') ? ['usb-hcd-uhci-test'] : []) +            \
  (config_all_devices.has_key('CONFIG_USB_UHCI') and                                        \
   config_all_devices.has_key('CONFIG_USB_EHCI') ? ['usb-hcd-ehci-test'] : []) +            \
  (config_all_devices.has_key('CONFIG_USB_XHCI_NEC') ? ['usb-hcd-xhci-test'] : []) +        \
  (config_all_devices.has_key('CONFIG_TPM_CRB') ? ['tpm-crb-test'] : []) +                  \
  (config_all_devices.has_key('CONFIG_TPM_CRB') ? ['tpm-crb-swtpm-test'] : []) +            \
  (config_all_devices.has_key('CONFIG_TPM_TIS_ISA') ? ['tpm-tis-test'] : []) +              \
  (config_all_devices.has_key('CONFIG_TPM_TIS_ISA') ? ['tpm-tis-swtpm-test'] : []) +        \
  (config_all_devices.has_key('CONFIG_RTL8139_PCI') ? ['rtl8139-test'] : []) +              \
  (config_all_devices.has_key('CONFIG_E1000E_PCI_EXPRESS') ? ['fuzz-e1000e-test'] : []) +   \
  (config_all_devices.has_key('CONFIG_MEGASAS_SCSI_PCI') ? ['fuzz-megasas-test'] : []) +    \
  (config_all_devices.has_key('CONFIG_LSI_SCSI_PCI') ? ['fuzz-lsi53c895a-test'] : []) +     \
  (config_all_devices.has_key('CONFIG_VIRTIO_SCSI') ? ['fuzz-virtio-scsi-test'] : []) +     \
  (config_all_devices.has_key('CONFIG_VIRTIO_BALLOON') ? ['virtio-balloon-test'] : []) + \
  (config_all_devices.has_key('CONFIG_Q35') ? ['q35-test'] : []) +                          \
  (config_all_devices.has_key('CONFIG_SB16') ? ['fuzz-sb16-test'] : []) +                   \
  (config_all_devices.has_key('CONFIG_SDHCI_PCI') ? ['fuzz-sdcard-test'] : []) +            \
  (config_all_devices.has_key('CONFIG_ESP_PCI') ? ['am53c974-test'] : []) +                 \
  (config_all_devices.has_key('CONFIG_AMD_IOMMU') ? ['amd-iommu-test'] : []) +             \
  (config_all_devices.has_key('CONFIG_VTD') ? ['intel-iommu-test'] : []) +                 \
  (config_all_devices.has_key('CONFIG_VTD') and
   config_all_devices.has_key('CONFIG_IOMMU_TESTDEV') ? ['iommu-intel-test', 'iommu-intel-inv-test'] : []) +      \
  (host_os != 'windows' and                                                                \
   config_all_devices.has_key('CONFIG_ACPI_ERST') ? ['erst-test'] : []) +                   \
  (config_all_devices.has_key('CONFIG_PCIE_PORT') and                                       \
   config_all_devices.has_key('CONFIG_VIRTIO_NET') and                                      \
   config_all_devices.has_key('CONFIG_Q35') and                                             \
   config_all_devices.has_key('CONFIG_VIRTIO_PCI') and                                      \
   slirp.found() ? ['virtio-net-failover'] : []) +                                          \
  (unpack_edk2_blobs and                                                                    \
   config_all_devices.has_key('CONFIG_HPET') and                                            \
   config_all_devices.has_key('CONFIG_PARALLEL') ? ['bios-tables-test'] : []) +             \
  qtests_pci +                                                                              \
  qtests_cxl +                                                                              \
  [
   'hd-geo-test',
   'boot-order-test',
   'device-plug-test',
   'drive_del-test',
   'cpu-plug-test',
   'migration-test',
  ]

if dbus_display and config_all_devices.has_key('CONFIG_VGA')
  qtests_i386 += ['dbus-display-test']
endif

dbus_daemon = find_program('dbus-daemon', required: false)
if dbus_daemon.found() and gdbus_codegen.found()
  qtests_i386 += ['dbus-vmstate-test']
  dbus_vmstate1 = custom_target('dbus-vmstate description',
                                build_by_default: true,
                                output: [ 'dbus-vmstate1.h', 'dbus-vmstate1.c'],
                                input: meson.project_source_root() / 'backends/dbus-vmstate1.xml',
                                command: [gdbus_codegen, '@INPUT@',
                                          '--interface-prefix', 'org.qemu',
                                          '--output-directory', meson.current_build_dir(),
                                          '--generate-c-code', '@BASENAME@']).to_list()
else
  dbus_vmstate1 = []
endif

qtests_x86_64 = qtests_i386 + \
  (config_all_devices.has_key('CONFIG_USB_OHCI_PCI') and \
   config_all_devices.has_key('CONFIG_I440FX') and \
   config_all_devices.has_key('CONFIG_USB_HID') ? \
    ['usb-ohci-transfer-test'] : [])

qtests_alpha = ['boot-serial-test'] + \
  qtests_filter + \
  (config_all_devices.has_key('CONFIG_VGA') ? ['display-vga-test'] : [])

qtests_avr = [ 'boot-serial-test' ]

# One registration for the MIPS register tests and the IX-brick under SHubs.
sgi_pic_qtests = \
  ((config_all_devices.has_key('CONFIG_SGI_PIC') and
    config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') and
    config_all_devices.has_key('CONFIG_PCI_BRIDGE')) or
   config_all_devices.has_key('CONFIG_ALTIX350') ? ['sgi-pic-test'] : [])

# qemu-system-x86_64 does not describe the Visual Workstations, so their
# test is added after qtests_x86_64 has copied the list.
qtests_i386 += (config_all_devices.has_key('CONFIG_SGI_VISWS') ?
  ['sgi-visws-describe-test'] : [])

# One registration for the three programs that describe SGI machines.
sgi_machine_describe_qtests = ['sgi-machine-describe-test']

qtests_ia64 = ['ia64-cpu-test', 'ia64-gdb-test'] + sgi_pic_qtests + \
  (config_all_devices.has_key('CONFIG_ALTIX350') and
   config_all_devices.has_key('CONFIG_ALTIX330') ?
   sgi_machine_describe_qtests : []) + \
  (config_all_devices.has_key('CONFIG_ALTIX350') ?
   ['sgi-altix350-test', 'sgi-altix350-multimodule-test', 'sgi-shub-test',
    'sgi-shub2-test', 'sgi-sn2-node-test', 'sgi-nl4-router-test',
    'sgi-nl3-router-test', 'sgi-tio-test', 'sgi-tioca-test', 'sgi-tiocp-test'] : []) + \
  (config_all_devices.has_key('CONFIG_ALTIX330') ?
   ['sgi-altix330-test', 'sgi-altix330-sii680-test'] : []) + \
  (config_all_devices.has_key('CONFIG_ALTIX3000') ?
   ['sgi-altix3000-test'] : []) + \
  (config_all_devices.has_key('CONFIG_ALTIX4700') ?
   ['sgi-altix4700-test'] : []) + \
  (config_all_devices.has_key('CONFIG_PRISM') ? ['sgi-prism-test'] : [])

qtests_hppa = \
  (config_all_accel.has_key('CONFIG_TCG') and \
   config_all_devices.has_key('CONFIG_GENERIC_LOADER') ? ['hppa-fpu-test'] : []) + \
  qtests_filter + \
  (config_all_devices.has_key('CONFIG_VGA') ? ['display-vga-test'] : [])

qtests_loongarch64 = qtests_filter + \
  (config_all_devices.has_key('CONFIG_LOONGARCH_VIRT') ? ['numa-test'] : []) + \
  (unpack_edk2_blobs ? ['bios-tables-test'] : []) + \
  ['boot-serial-test',
   'cpu-plug-test',
   'migration-test']

qtests_m68k = ['boot-serial-test'] + \
  (config_all_devices.has_key('CONFIG_CF_CORE_TEST') ? ['cf-core-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_L1_BOARD') ? ['sgi-l1-board-test'] : []) + \
  qtests_filter

qtests_microblaze = ['boot-serial-test'] + \
  qtests_filter

qtests_mips = \
  qtests_filter + \
  (config_all_devices.has_key('CONFIG_ISA_TESTDEV') ? ['endianness-test'] : []) +            \
  (config_all_devices.has_key('CONFIG_VGA') ? ['display-vga-test'] : [])

qtests_mipsel = qtests_mips

# The Magnum and Pica machines need a 64-bit target.
qtests_jazz = config_all_devices.has_key('CONFIG_JAZZ') ? ['rc4030-reset-test'] : []

# Origin 200 normally selects Lucent OHCI, but a minimal device configuration
# can disable the controller while retaining the machine.
sn0_ohci_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_SN0') ?
    ['usb-lucent-ohci-test'] : [])
if not config_all_devices.has_key('CONFIG_USB_OHCI_PCI')
  sn0_ohci_qtests = []
endif

# The XBridge qtests use test-only XIO and PCI endpoints.  Keep the
# registration visible under the device guard, then omit tests whose fixtures
# are not present in a minimal device build. sn1-xbridge-test also carries a
# private origin300 host-error case that needs the full SN1 board, unlike
# its other cases' bare test-only head; gate that name on CONFIG_SGI_SN1 too.
sn1_xbridge_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_XBRIDGE') ?
    ['sn1-xbridge-chip-test', 'sn1-xbridge-xbow-test',
     'sn1-xbridge-little-endian-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-xbridge-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES')
  sn1_xbridge_qtests = []
elif not config_all_devices.has_key('CONFIG_PCI')
  sn1_xbridge_qtests = ['sn1-xbridge-xbow-test']
elif not config_all_devices.has_key('CONFIG_PCI_BRIDGE') or \
     not config_all_devices.has_key('CONFIG_IOMMU_TESTDEV')
  sn1_xbridge_qtests = ['sn1-xbridge-chip-test',
                        'sn1-xbridge-xbow-test',
                        'sn1-xbridge-little-endian-test']
endif

sn1_pci_expansion_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') and
   config_all_devices.has_key('CONFIG_IOMMU_TESTDEV') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-pci-expansion-module-test', 'sgi-pci-expansion-ni-test'] : [])

sn0_mgras_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_MGRAS') and
   config_all_devices.has_key('CONFIG_SGI_SN0') ?
    ['sgi-mgras-board-test', 'sgi-mgras-migration-test',
     'sgi-mgras-irq-test',
     'sgi-replay-test'] : [])

# The Crossbow qtest builds its own populated switch out of test-only
# XIO endpoints.  Keep the registration under the machine guard, then
# omit it where that fixture is not present in a minimal device build.
sn0_xbow_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_SN0') ? ['sn0-xbow-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES')
  sn0_xbow_qtests = []
endif

sn0_router_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_SN0') ?
    ['sn0-router-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES')
  sn0_router_qtests = []
endif

sn0_xbow_transport_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_SN0') ?
    ['sn0-xbow-transport-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES')
  sn0_xbow_transport_qtests = []
endif

# sgi-baseio's presets, sgi-pci-expansion, and the XIO board base class
# share this file: none of them has a machine of its own yet, so each
# needs only its own test fixture guard rather than SGI_SN0/SGI_SN1, and
# the merged file needs both guards since it exercises fixtures built
# under each.
sgi_board_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') ?
    ['sgi-board-test'] : [])

# Cards that ship behind a Bridge, on the libqos head: one Bridge and the
# memory a card transfers into, under -M none.  Each card carries its own
# device guard; drop the lot if the head's two devices are not configured.
sgi_bridge_card_qtests = \
  (config_all_devices.has_key('CONFIG_TSB12LV22') ? ['tsb12lv22-test'] : []) + \
  (config_all_devices.has_key('CONFIG_USB_OHCI_PCI') and
   config_all_devices.has_key('CONFIG_USB_EHCI_PCI') ?
    ['usb-nec-hcd-test'] : []) + \
  (config_all_devices.has_key('CONFIG_TIGON') ? ['tigon-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_RAD1_AUDIO') ?
    ['sgi-rad1-pci-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SONIC_HDSP') ?
    ['sgi-sonic-hdsp-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SONIC_USP') ?
    ['sgi-sonic-usp-test'] : []) + \
  (config_all_devices.has_key('CONFIG_XFRAME_PCI') ? ['xframe-test'] : []) + \
  (config_all_devices.has_key('CONFIG_BCM570X') ? ['bcm570x-test'] : []) + \
  (config_all_devices.has_key('CONFIG_QLOGIC_ISP_SCSI_PCI') ?
    ['qlogic-isp-migration-test'] : []) + \
  (config_all_devices.has_key('CONFIG_QLOGIC_ISP2200_PCI') ?
    ['qlogic-isp2200-migration-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_DBRICK') ? ['sgi-dbrick-test'] : []) + \
  (slirp.found() and config_all_devices.has_key('CONFIG_SGI_IOC3') ?
    ['sgi-ioc3-eth-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_BRIDGE') or \
   not config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES')
  sgi_bridge_card_qtests = []
endif

# The Origin 200 is a 64-bit machine, so its tests cannot be shared with the
# 32-bit mips targets, where the machine does not exist.
sn1_board_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_BIC_BOARD_INTERFACE') and
   config_all_devices.has_key('CONFIG_TEST_DEVICES') ?
    ['sgi-bic-board-interface-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_L1') ?
    ['sn1-l1-test', 'sgi-l1-o3k-test', 'sgi-l1-cxbrick-test',
     'sgi-l1-pbay-test', 'sgi-l1-link-test',
     'sgi-l1-signal-link-test', 'sgi-l1-attach-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_PBAY') ?
    ['sgi-pbay-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_BEDROCK_MD') ?
    ['sn1-bedrock-md-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') ?
    ['sgi-command-port-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_BEDROCK_IO') ?
    ['sn1-bedrock-io-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_BEDROCK_LB') ?
    ['sn1-bedrock-lb-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_BEDROCK_XB') ?
    ['sn1-bedrock-xb-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_BEDROCK_FLASH') ?
    ['sn1-bedrock-flash-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_BEDROCK') ?
    ['sn1-bedrock-pi-test', 'sn1-bedrock-test', 'sn1-bedrock-link-test'] :
    []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN1_ROUTER_TEST') ?
    ['sgi-sn1-router-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN1') and
   config_all_devices.has_key('CONFIG_SGI_SN0') ?
    ['sgi-chip-release-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-address-map-test', 'sn1-cross-node-test',
     'sn1-cpu-identity-test', 'sn1-directory-state-test',
     'sn1-restart-le-test',
     'sn1-io8-scsi-test',
     'sn1-pi-gfx-test', 'sn1-pi-polled-read-test',
     'sn1-slice-low-test',
     'sn1-fuel-test', 'sn1-fuel-usb-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN1') and
   config_all_devices.has_key('CONFIG_SGI_DM8_AUDIO') ?
    ['sgi-dm8-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN1') and
   config_all_devices.has_key('CONFIG_SGI_DM8_AUDIO') and
   config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') and
   config_all_devices.has_key('CONFIG_TI_PCI2050') ?
    ['sgi-dm8-pic-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_ODYSSEY') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-pio-forward-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_ODYSSEY') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-fuel-vpro-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_ODYSSEY') and
   config_all_devices.has_key('CONFIG_SGI_XT_DIGVID') and
   config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sgi-dm3-test'] : []) + \
  (config_all_devices.has_key('CONFIG_TIGON') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-option-tigon-test'] : []) + \
  (config_all_devices.has_key('CONFIG_BCM570X') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-option-bcm570x-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_RAD1_AUDIO') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-rad1-pci-test'] : [])

sn0_machine_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_SN0') ? ['sn0-mttcg-test',
                                                   'sn0-forward-progress-test',
                                                   'sn0-r10k-test',
                                                   'sn0-restart-le-test',
                                                   'sn0-r10k-perf-migration-test',
                                                   'sn0-address-map-test',
                                                   'sn0-bridge-test',
                                                   'sn0-ioc3-test',
                                                   'sn0-ioc3-kbc-routing-test',
                                                   'sn0-ioc3-parallel-test',
                                                   'sn0-ioc3-serial-test',
                                                   'sn0-qlogic-isp-test',
                                                   'sn0-isp12160-test',
                                                   'sn0-xframe-test',
                                                   'sn0-tigon-test',
                                                   'sn0-bcm570x-test',
                                                   'sn0-hub-test',
                                                   'sn0-pi-error-test',
                                                   'sn0-pi-gfx-test',
                                                   'sn0-pio-forward-test',
                                                   'sn0-pi-link-test',
                                                   'sn0-i2c-test',
                                                   'sn0-elsc-test',
                                                   'sn0-elsc-nvram-test',
                                                   'sn0-widget-decode-test',
                                                   'sn0-bridge-invalid-addr-test',
                                                   'sn0-bridge-master-timeout-test',
                                                   'sgi-bridge-bus-test',
                                                   'sgi-bridge-little-endian-test',
                                                   'sn0-bridge-flash-test',
                                                   'sn0-origin2000-test',
                                                   'sn0-baseio-test',
                                                   'sn0-bridge-identity-test',
                                                   'sn0-module-management-test',
                                                   'sn0-module-domain-test',
                                                   'sn0-origin2000-pflash-test',
                                                   'sn0-cross-node-test',
                                                   'sn0-migration-test',
                                                   'sgi-migration-roundtrip-test',
                                                   'sn0-snapshot-test',
                                                   'sn0-ds1685-test',
                                                   'sn0-fabric-test',
                                                   'sn0-hub-inbound-test',
                                                   'sn0-qtest-cpu-test',
                                                   'sgi-debug-tools-test',
                                                   'sn-builder-test',
                                                   'sgi-synthetic-serial-test',
                                                   'sn-node-population-test',
                                                   'sgi-machine-storage-test',
                                                   'sn0-pci-shoehorn-test',
                                                   'sn0-pci-carrier-test',
                                                   'sn0-menet-test',
                                                   'sn0-mscsi-test',
                                                   'sn0-gigachannel-test',
                                                   ] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_SN1') and
   config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_SGI_O2') and have_sgi_gpu ?
   ['sgi-idle-detect-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_KONA') and
   config_all_devices.has_key('CONFIG_SGI_SN0') ?
   ['sn0-origin2000-kona-test',
    'sn0-origin2000-kona-3d-test',
    'sn0-origin2000-kona-bringup-test',
    'sn0-origin2000-kona-config-test',
    'sn0-origin2000-kona-eeprom-test',
    'sn0-origin2000-kona-video-test',
    'sn0-origin2000-kona-heads-test',
    'sn0-origin2000-kona-gvo-test',
    'sn0-origin2000-kona-tvo-test',
    'sn0-origin2000-kona-scanout-test',
    'sgi-scanout-overlay-test',
    'sn0-origin2000-kona-pixel-test',
    'sn0-origin2000-kona-context-test',
    'sn0-origin2000-kona-pi-credit-test',
    'sn0-origin2000-kona-worker-test',
    'sn0-onyx2-test',
    'sn0-display-heads-test'] : [])

sgi_qtests = \
  ['ds1742-test', 'r3000-cpu-test', 'r5000-cpu-test', 'rm7000a-cpu-test',
   'sgi-fpu-l-format-test'] + \
  (config_all_devices.has_key('CONFIG_M48T35') and
   config_all_devices.has_key('CONFIG_DS1685') ?
    ['sgi-store-format-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_MACE') ?
    ['sgi-mace-eth-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_O2_ROM') ? ['sgi-o2-rom-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_O2') ?
    ['o2-r10k-scache-reset-test', 'o2-little-endian-test',
     'o2-timer-read-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_O2') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['sgi-o2-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['sgi-heart-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_DISPLAY') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['sgi-ram-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') ?
    ['sgi-heart-cpu-test', 'r10000-identity-test', 'ics1890-test',
     'octane-timer-test', 'octane-restart-le-test',
     'octane-smp-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['octane-test', 'octane-pci-boards-test',
     'octane-xt-digvid-test', 'octane-xt-digvid-video-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_GALILEO') and
   config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['galileo-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_MGRAS') and
   config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['octane-mgras-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_MGRAS') and
   config_all_devices.has_key('CONFIG_SGI_OCTANE') ?
    ['octane-mgras-poll-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_SGI_ODYSSEY') ?
    ['octane-vpro-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_SGI_ODYSSEY') ?
    ['octane-vpro-store-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_SGI_ODYSSEY') and
   config_all_devices.has_key('CONFIG_SGI_GPU_TEST') ?
    ['sgi-odyssey-lend-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_KONA') and
   config_all_devices.has_key('CONFIG_SGI_GPU_TEST') ?
    ['sgi-kona-lend-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_MGRAS') and
   config_all_devices.has_key('CONFIG_SGI_GPU_TEST') ?
    ['sgi-mgras-lend-test'] : []) + \
  (have_sgi_gpu ? ['display-shm-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_GPU_TEST') ? ['sgi-gpu-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_MC_GDMA_TEST') ?
    ['sgi-mc-dma-test', 'sgi-pic1-dma-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_SGI_ODYSSEY') and
   config_all_devices.has_key('CONFIG_MALTA') and
   config_all_devices.has_key('CONFIG_VGA') and host_os != 'windows' ?
    ['display-shm-machine-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_AIC1160_PCI') ?
    ['sgi-fc-board-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_SGI_DIVO') ?
    ['sgi-divo-board-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_XT_DIGVID') ?
    ['sgi-xt-hdio-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sgi-catalogue-launch-test'] + sgi_machine_describe_qtests : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_SN1') and
   config_all_devices.has_key('CONFIG_PSITECH_RAD4') ?
    ['sgi-graphics-pipes-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_BOARD_CDROM') ?
    ['sgi-cdrom-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_INDIGO') ?
    ['dp8573a-test', 'sgi-hal1-test', 'sgi-hpc1-dsp-test',
     'sgi-hpc1-test', 'sgi-indigo-r4000-scc-test',
     'sgi-indigo-r3000-test', 'sgi-indigo-r4000-test', 'sgi-int2-test',
     'sgi-kbd-mouse-test', 'sgi-lg1-test', 'sgi-mc-test', 'sgi-pic1-test',
     'seeq8003-test', 'sgi-wd33c93-test', 'z85c30-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_INDIGO') and
   config_all_devices.has_key('CONFIG_SGI_GR2') ?
    ['sgi-gr2-test'] : []) + \
  sn0_router_qtests + \
  sn0_ohci_qtests + \
  sgi_bridge_card_qtests + \
  sn1_board_qtests + \
  sn0_machine_qtests + \
  (config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn-promdata-window-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_SN1') and
   is_variable('qemu_sgi_machine_init') ?
    ['sgi-machine-init-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_SN1') and
   config_all_devices.has_key('CONFIG_SGI_OCTANE') ?
    ['sgi-identity-props-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sgi-origin300-memory-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_ODYSSEY') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-odyssey-test', 'sn1-odyssey-query-test'] : []) + \
  (config_all_devices.has_key('CONFIG_PSITECH_RAD4') and
   config_all_devices.has_key('CONFIG_SGI_SN0') ?
    ['psitech-rad4-test'] : []) + \
  (config_all_devices.has_key('CONFIG_PSITECH_RAD1') and
   config_all_devices.has_key('CONFIG_SGI_SN0') ?
    ['psitech-rad1-test'] : []) + \
  sn0_xbow_qtests + \
  sn0_xbow_transport_qtests + \
  sn1_xbridge_qtests + \
  sn1_pci_expansion_qtests + \
  (config_all_devices.has_key('CONFIG_SGI_IOC4') and \
   config_all_devices.has_key('CONFIG_SGI_XBRIDGE') ? \
    ['sgi-ioc4-test'] : []) + \
  sgi_pic_qtests + \
  (config_all_devices.has_key('CONFIG_SGI_PIC') and
   config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') and
   config_all_devices.has_key('CONFIG_PCI_BRIDGE') ?
    ['sgi-pic-little-endian-test'] : []) + \
  (config_all_devices.has_key('CONFIG_ATI_R300') and
   config_all_devices.has_key('CONFIG_SGI_PIC') and
   config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') and
   config_all_devices.has_key('CONFIG_PCI_BRIDGE') ?
    ['ati-r300-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_PIC') and
   config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') and
   config_all_devices.has_key('CONFIG_TI_PCI2050') ?
    ['ti-pci2050-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_PIC') and
   config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') and
   config_all_devices.has_key('CONFIG_PCI_BRIDGE') ?
    ['sgi-pic-empty-slot-test'] : []) + \
  sn0_mgras_qtests + \
  sgi_board_qtests + \
  (config_all_devices.has_key('CONFIG_SGI_O2_GBE') ?
    ['sgi-gbe-test', 'sgi-flatpanel-test'] : [])

# One test reads the reset values of every marked register table of the SGI
# manual pages, each from the device or machine its marker names, so it needs
# all of them.
sgi_register_reset_configs = [
  'CONFIG_BCM570X', 'CONFIG_PCF8584', 'CONFIG_PSITECH_RAD1',
  'CONFIG_PSITECH_RAD4', 'CONFIG_QLOGIC_ISP_SCSI_PCI', 'CONFIG_SGI_BEDROCK_NI',
  'CONFIG_SGI_ELSC', 'CONFIG_SGI_HUB', 'CONFIG_SGI_IOC3', 'CONFIG_SGI_IOC4',
  'CONFIG_SGI_KONA', 'CONFIG_SGI_L1', 'CONFIG_SGI_MACE', 'CONFIG_SGI_MGRAS',
  'CONFIG_SGI_O2_GBE', 'CONFIG_SGI_OCTANE', 'CONFIG_SGI_ODYSSEY',
  'CONFIG_SGI_PIC', 'CONFIG_SGI_SN0', 'CONFIG_SGI_SN1',
  'CONFIG_SGI_TEST_FIXTURES', 'CONFIG_SGI_VICE', 'CONFIG_SGI_XBRIDGE',
  'CONFIG_TIGON', 'CONFIG_TSB12LV22', 'CONFIG_USB_OHCI_PCI',
  'CONFIG_XFRAME_PCI',
]
sgi_register_reset_qtests = ['sgi-register-reset-test']
sgi_register_reset_missing = []
foreach config : sgi_register_reset_configs
  if not config_all_devices.has_key(config)
    sgi_register_reset_qtests = []
    sgi_register_reset_missing += config
  endif
endforeach
# The board and the Octane were the whole condition once. A build that keeps
# them but drops a device the pages are read from would otherwise lose the
# test without a word.
if sgi_register_reset_missing.length() > 0 and \
   config_all_devices.has_key('CONFIG_SGI_MACE') and \
   config_all_devices.has_key('CONFIG_SGI_OCTANE')
  warning('sgi-register-reset-test is not built: ' +
          ', '.join(sgi_register_reset_missing) + ' is off')
endif

qtests_mips64 = qtests_mips + qtests_jazz + sgi_qtests + ['qtest-debug-test',
                                              'r10k-cache-index-ops-test'] + \
  (config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') ?
    ['qtest-irq-test'] : []) + \
  (config_all_devices.has_key('CONFIG_MALTA') ?
    ['wacom-iv-test', 'ycable-test', 'rfc2217-test'] : []) + \
  (config_all_devices.has_key('CONFIG_MALTA') and
   config_all_devices.has_key('CONFIG_SGI_INDIGO') ?
    ['r4000-sc-tags-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_VICE') ?
    ['sgi-vice-test', 'sgi-vice-msp-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_CRIME') ? ['sgi-crime-test', 'sgi-crime-mte-test', 'sgi-crime-render-test', 'sgi-crime-legacy-test', 'sgi-crime-invalid-clear-test', 'sgi-crime-drain-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_CRIME') and
   config_all_devices.has_key('CONFIG_SGI_DISPLAY') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['sgi-crime-ram-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_CRIME') and
   config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') ?
    ['sgi-crime-error-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_MACE') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['sgi-mace-test', 'sgi-mace-ps2-test', 'sgi-mace-video-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_MACE') and
   config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['sgi-mace-serial-dma-test', 'sgi-mace-audio-test',
     'sgi-mace-i2c-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_MACE') and
   config_all_devices.has_key('CONFIG_ONEWIRE') ?
    ['sgi-mace-id-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_O2') ?
    ['sgi-o2-platform-inputs-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_O2') and
   config_all_devices.has_key('CONFIG_ONEWIRE') ?
    ['sgi-o2-id-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_MACE') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') and
   config_all_devices.has_key('CONFIG_SGI_TEST_FIXTURES') ?
    ['sgi-mace-dma-test'] : []) + \
  sgi_register_reset_qtests

qtests_mips64el = qtests_mips + qtests_jazz + \
  (config_all_devices.has_key('CONFIG_JAZZ') ? sgi_machine_describe_qtests : [])

qtests_ppc = \
  qtests_filter + \
  (config_all_devices.has_key('CONFIG_ISA_TESTDEV') ? ['endianness-test'] : []) +            \
  (config_all_accel.has_key('CONFIG_TCG') ? ['prom-env-test'] : []) +                              \
  (config_all_accel.has_key('CONFIG_TCG') ? ['boot-serial-test'] : []) +                           \
  ['boot-order-test']

qtests_ppc64 = \
  qtests_ppc + \
  (config_all_devices.has_key('CONFIG_PSERIES') ? ['device-plug-test'] : []) +               \
  (config_all_devices.has_key('CONFIG_POWERNV') ? ['pnv-xscom-test'] : []) +                 \
  (config_all_devices.has_key('CONFIG_POWERNV') ? ['pnv-xive2-test'] : []) +                 \
  (config_all_devices.has_key('CONFIG_POWERNV') ? ['pnv-spi-seeprom-test'] : []) +           \
  (config_all_devices.has_key('CONFIG_POWERNV') ? ['pnv-host-i2c-test'] : []) +              \
  (config_all_devices.has_key('CONFIG_POWERNV') ? ['pnv-phb-test'] : []) +                  \
  (config_all_devices.has_key('CONFIG_PSERIES') ? ['numa-test'] : []) +                      \
  (config_all_devices.has_key('CONFIG_PSERIES') ? ['rtas-test'] : []) +                      \
  (slirp.found() ? ['pxe-test'] : []) +              \
  (config_all_devices.has_key('CONFIG_USB_UHCI') ? ['usb-hcd-uhci-test'] : []) +             \
  (config_all_devices.has_key('CONFIG_USB_XHCI_NEC') ? ['usb-hcd-xhci-test'] : []) +         \
  qtests_pci + ['migration-test', 'cpu-plug-test', 'drive_del-test']

qtests_sh4 = (config_all_devices.has_key('CONFIG_ISA_TESTDEV') ? ['endianness-test'] : []) + \
  (config_all_devices.has_key('CONFIG_PFLASH_CFI02') and
   config_all_devices.has_key('CONFIG_R2D') ?
     ['pflash-cfi02-test'] : [])
qtests_sh4eb = (config_all_devices.has_key('CONFIG_ISA_TESTDEV') ? ['endianness-test'] : [])

qtests_sparc = ['prom-env-test', 'm48t59-test', 'boot-serial-test'] + \
  qtests_filter

qtests_sparc64 = \
  (config_all_devices.has_key('CONFIG_ISA_TESTDEV') ? ['endianness-test'] : []) +            \
  qtests_filter + \
  ['prom-env-test', 'boot-serial-test']

qtests_npcm7xx = \
  ['npcm7xx_adc-test',
   'npcm7xx_gpio-test',
   'npcm7xx_pwm-test',
   'npcm7xx_rng-test',
   'npcm7xx_sdhci-test',
   'npcm7xx_smbus-test',
   'npcm7xx_timer-test',
   'npcm7xx_watchdog_timer-test'] + \
   (slirp.found() ? ['npcm7xx_emc-test'] : [])
qtests_npcm8xx = \
  ['npcm_gmac-test']
qtests_aspeed = \
  ['aspeed-acry-test',
   'aspeed_gpio-test',
   'aspeed_hace-test',
   'aspeed-sbc-test',
   'aspeed_scu-test',
   'aspeed_smc-test']
qtests_aspeed64 = \
  ['ast2700-gpio-test',
   'ast2700-hace-test',
   'ast2700-sgpio-test',
   'ast2700-smc-test']

qtests_stm32l4x5 = \
  ['stm32l4x5_exti-test',
   'stm32l4x5_syscfg-test',
   'stm32l4x5_rcc-test',
   'stm32l4x5_gpio-test',
   'stm32l4x5_usart-test']

qtests_exynos4210 = \
  ['exynos4210_uart_fifo-test']

qtests_arm = \
  (config_all_devices.has_key('CONFIG_OLIMEX_STM32_H405') ? \
   ['stm32f405-timer-test', 'stm32f405-rcc-test'] : []) + \
  (config_all_devices.has_key('CONFIG_NETDUINO2') and
   config_all_devices.has_key('CONFIG_SSI_M25P80') ? ['stm32f2xx-spi-test'] : []) + \
  (config_all_devices.has_key('CONFIG_MPS2') ? ['sse-timer-test'] : []) + \
  (config_all_devices.has_key('CONFIG_CMSDK_APB_DUALTIMER') ? ['cmsdk-apb-dualtimer-test'] : []) + \
  (config_all_devices.has_key('CONFIG_CMSDK_APB_TIMER') ? ['cmsdk-apb-timer-test'] : []) + \
  (config_all_devices.has_key('CONFIG_STELLARIS') or
   config_all_devices.has_key('CONFIG_MPS2') ? ['cmsdk-apb-watchdog-test'] : []) + \
  (config_all_devices.has_key('CONFIG_ASPEED_SOC') ? qtests_aspeed : []) + \
  (config_all_devices.has_key('CONFIG_NPCM7XX') ? qtests_npcm7xx : []) + \
  (config_all_devices.has_key('CONFIG_ZYNQ') ? ['xilinx-zynq-sdhci-test'] : []) + \
  (config_all_devices.has_key('CONFIG_GENERIC_LOADER') ? ['hexloader-test'] : []) + \
  (config_all_devices.has_key('CONFIG_TPM_TIS_I2C') ? ['tpm-tis-i2c-test', 'tpm-tis-i2c-swtpm-test'] : []) + \
  (config_all_devices.has_key('CONFIG_VEXPRESS') ? ['test-arm-mptimer'] : []) + \
  (config_all_devices.has_key('CONFIG_MICROBIT') ? ['microbit-test'] : []) + \
  (config_all_devices.has_key('CONFIG_STM32L4X5_SOC') ? qtests_stm32l4x5 : []) + \
  (config_all_devices.has_key('CONFIG_FSI_APB2OPB_ASPEED') ? ['aspeed_fsi-test'] : []) + \
  (config_all_devices.has_key('CONFIG_CAN_FLEXCAN') ? ['flexcan-test'] : []) + \
  (config_all_devices.has_key('CONFIG_STM32L4X5_SOC') and
   config_all_devices.has_key('CONFIG_DM163')? ['dm163-test'] : []) + \
  ['arm-cpu-features',
   'boot-serial-test'] + \
  (config_all_devices.has_key('CONFIG_ALLWINNER_A10')? ['allwinner-gpio-test'] : [])

# TODO: once aarch64 TCG is fixed on ARM 32 bit host, make bios-tables-test unconditional
qtests_aarch64 = \
  (cpu != 'arm' and unpack_edk2_blobs ? ['bios-tables-test'] : []) +                            \
  (config_all_accel.has_key('CONFIG_TCG') and config_all_devices.has_key('CONFIG_TPM_TIS_SYSBUS') ?            \
    ['tpm-tis-device-test', 'tpm-tis-device-swtpm-test'] : []) +                                         \
  (config_all_devices.has_key('CONFIG_XLNX_ZYNQMP_ARM') ? ['xlnx-can-test', 'fuzz-xlnx-dp-test'] : []) + \
  (config_all_devices.has_key('CONFIG_XLNX_VERSAL') ? ['xlnx-canfd-test', 'xlnx-versal-trng-test'] : []) + \
  (config_all_devices.has_key('CONFIG_RASPI') ? ['bcm2835-dma-test', 'bcm2835-i2c-test', 'bcm2835-ic-test'] : []) +  \
  (config_all_devices.has_key('CONFIG_RASPI') and host_os != 'windows' ?
    ['bcm2838-genet-test'] : []) + \
  (config_all_accel.has_key('CONFIG_TCG') and                                            \
   config_all_devices.has_key('CONFIG_TPM_TIS_I2C') ? ['tpm-tis-i2c-test', 'tpm-tis-i2c-swtpm-test'] : []) + \
  (config_all_devices.has_key('CONFIG_ASPEED_SOC') ? qtests_aspeed64 : []) + \
  (config_all_devices.has_key('CONFIG_NPCM8XX') ? qtests_npcm8xx : []) + \
  (config_all_devices.has_key('CONFIG_EXYNOS4') ? qtests_exynos4210 : []) + \
  (config_all_devices.has_key('CONFIG_IOMMU_TESTDEV') and
   config_all_devices.has_key('CONFIG_ARM_VIRT') ?
   ['iommu-smmuv3-test'] : []) + \
  (config_all_devices.has_key('CONFIG_WDT_SBSA') ? ['sbsa-gwdt-test'] : []) + \
  qtests_cxl +                                                                                  \
  ['arm-cpu-features',
   'numa-test',
   'boot-serial-test',
   'migration-test']

qtests_s390x = \
  (slirp.found() ? ['pxe-test'] : []) + \
  qtests_filter + \
  ['boot-serial-test',
   'drive_del-test',
   'device-plug-test',
   'virtio-ccw-test',
   'cpu-plug-test',
   'migration-test']

qtests_riscv32 = \
  (config_all_devices.has_key('CONFIG_SIFIVE_E_AON') ? ['sifive-e-aon-watchdog-test'] : [])

qtests_riscv64 = ['riscv-csr-test'] + \
  (unpack_edk2_blobs ? ['bios-tables-test'] : []) + \
  (config_all_devices.has_key('CONFIG_IOMMU_TESTDEV') and
   config_all_devices.has_key('CONFIG_RISCV_IOMMU') ?
   ['iommu-riscv-test'] : []) + \
  (config_all_devices.has_key('CONFIG_K230') ?
   ['k230-ddr-test', 'k230-wdt-test', 'k230-gsdma-test', 'k230-decomp-gzip-test'] : []) + \
   ['milkv-duo-test']

qtests_hexagon = ['boot-serial-test', 'hexagon-config-test', 'l2vic-test',
                  'qcom-dsp-test',
                  'qct-qtimer-test']

qos_test_ss = ss.source_set()
qos_test_ss.add(
  'ac97-test.c',
  'adc128d818-test.c',
  'adm1272-test.c',
  'adm1266-test.c',
  'ds1338-test.c',
  'e1000-test.c',
  'eepro100-test.c',
  'es1370-test.c',
  'lsm303dlhc-mag-test.c',
  'isl_pmbus_vr-test.c',
  'max34451-test.c',
  'megasas-test.c',
  'ne2000-test.c',
  'tulip-test.c',
  'nvme-test.c',
  'pca9545-test.c',
  'pca9552-test.c',
  'pca9554-test.c',
  'pca9555-test.c',
  'pci-test.c',
  'pcnet-test.c',
  'adaptec-aic1160-test.c',
  'sgi-divo-test.c',
  'qlogic-isp-test.c',
  'qlogic-isp2200-test.c',
  'rs5c372-test.c',
  'scsi-tape-test.c',
  'sdhci-test.c',
  'spapr-phb-test.c',
  'tmp105-test.c',
  'emc141x-test.c',
  'usb-hcd-ohci-test.c',
  'virtio-test.c',
  'virtio-blk-test.c',
  'virtio-net-test.c',
  'virtio-rng-test.c',
  'virtio-scsi-test.c',
  'virtio-iommu-test.c',
  'vmxnet3-test.c',
  'igb-test.c',
  'ufs-test.c',
  'riscv-iommu-test.c',
)

if config_all_devices.has_key('CONFIG_VIRTIO_SERIAL')
  qos_test_ss.add(files('virtio-serial-test.c'))
endif
if config_all_devices.has_key('CONFIG_IP_OCTAL_232')
  qos_test_ss.add(files('ipoctal232-test.c'))
endif

if host_os != 'windows'
  qos_test_ss.add(files('e1000e-test.c'))
endif
if have_virtfs
  qos_test_ss.add(files('virtio-9p-test.c'))
  qos_test_ss.add(files('virtio-9p-race-test.c'))
endif
if have_vhost_user
  qos_test_ss.add(files('vhost-user-test.c'))
endif
if have_tools and have_vhost_user_blk_server
  qos_test_ss.add(files('vhost-user-blk-test.c'))
endif

tpmemu_files = ['tpm-emu.c', 'tpm-util.c', 'tpm-tests.c']

test_migration_files = [files(
  'migration/bootfile.c',
  'migration/framework.c',
  'migration/migration-qmp.c',
  'migration/migration-util.c',
  'migration/compression-tests.c',
  'migration/cpr-tests.c',
  'migration/file-tests.c',
  'migration/misc-tests.c',
  'migration/precopy-tests.c',
  'migration/postcopy-tests.c',
)]

migration_tls_files = []
if gnutls.found()
  migration_tls_files = [files('migration/tls-tests.c',
                               '../unit/crypto-tls-psk-helpers.c'), gnutls]

  if tasn1.found()
    migration_tls_files += [files('../unit/crypto-tls-x509-helpers.c'), tasn1]
  endif
endif

migration_colo_files = []
if get_option('replication').allowed()
  migration_colo_files = [files('migration/colo-tests.c')]
endif

qtests = {
  'aspeed-acry-test': [files('aspeed-acry-test.c'),
                       crypto],
  'aspeed_hace-test': [files('aspeed-hace-utils.c', 'aspeed_hace-test.c'),
                       crypto],
  'aspeed-sbc-test': [files('aspeed-sbc-test.c'), crypto],
  'aspeed_smc-test': files('aspeed-smc-utils.c', 'aspeed_smc-test.c'),
  'ast2700-hace-test': [files('aspeed-hace-utils.c', 'ast2700-hace-test.c'),
                        crypto],
  'ast2700-smc-test': files('aspeed-smc-utils.c', 'ast2700-smc-test.c'),
  'bios-tables-test': [io, 'boot-sector.c', 'acpi-utils.c', 'tpm-emu.c'],
  'cdrom-test': files('boot-sector.c'),
  'dbus-vmstate-test': files('migration/migration-qmp.c',
                             'migration/migration-util.c') + dbus_vmstate1 +
                       [gio],
  'erst-test': files('erst-test.c'),
  'ivshmem-test': [rt, '../../contrib/ivshmem-server/ivshmem-server.c'],
  'migration-test': test_migration_files + migration_tls_files + migration_colo_files,
  'pxe-test': files('boot-sector.c'),
  'pnv-xive2-test': files('pnv-xive2-common.c', 'pnv-xive2-flush-sync.c',
                          'pnv-xive2-nvpg_bar.c'),
  'qos-test': [chardev, io, qos_test_ss.apply({}).sources()],
  'sgi-altix350-test': files('../../hw/mips/sgi/initial-flash.c'),
  'sgi-altix4700-test': files('../../hw/mips/sgi/initial-flash.c'),
  'tpm-crb-swtpm-test': [io, tpmemu_files],
  'tpm-crb-test': [io, tpmemu_files],
  'tpm-tis-swtpm-test': [io, tpmemu_files, 'tpm-tis-util.c'],
  'tpm-tis-test': [io, tpmemu_files, 'tpm-tis-util.c'],
  'tpm-tis-i2c-test': [io, tpmemu_files, 'tpm-tis-i2c-util.c', 'qtest_aspeed.c'],
  'tpm-tis-i2c-swtpm-test': [io, tpmemu_files, 'tpm-tis-i2c-util.c', 'qtest_aspeed.c'],
  'tpm-tis-device-swtpm-test': [io, tpmemu_files, 'tpm-tis-util.c'],
  'tpm-tis-device-test': [io, tpmemu_files, 'tpm-tis-util.c'],
  'virtio-net-failover': test_migration_files,
  'vmgenid-test': files('boot-sector.c', 'acpi-utils.c'),
  'netdev-socket': files('netdev-socket.c', '../unit/socket-helpers.c'),
}

if vnc.found()
  gvnc = dependency('gvnc-1.0', method: 'pkg-config', required: false)
  if gvnc.found()
    qtests += {'vnc-display-test': [gvnc, keymap_targets]}
    qtests_generic += [ 'vnc-display-test' ]
    if have_qemu_vnc and dbus_display and config_all_devices.has_key('CONFIG_VGA')
      dbus_vnc_test_deps = [dbus_display1, qemu_vnc1, gio, gvnc, keymap_targets]
      if gnutls.found() and tasn1.found()
        dbus_vnc_test_deps += [files('../unit/crypto-tls-x509-helpers.c'),
                               gnutls, tasn1]
      endif
      qtests += {'dbus-vnc-test': dbus_vnc_test_deps}
      qtests_x86_64 += ['dbus-vnc-test']
    endif
  endif
endif

if dbus_display
  qtests += {'dbus-display-test': [dbus_display1, gio]}
endif

# The test viewer takes IOSurface slots over Mach.
if host_os == 'darwin'
  mach_viewer = dependency('appleframeworks',
                           modules: ['IOSurface', 'CoreFoundation'])
  foreach t : ['display-shm-test', 'display-shm-machine-test', 'ati-r300-test',
               'sgi-gr2-test', 'sgi-lg1-test',
               'psitech-rad4-test',
               'octane-xt-digvid-video-test',
               'sgi-arsenic-test',
               'sn0-origin2000-kona-scanout-test',
               'sn0-origin2000-kona-gvo-test',
               'sgi-prism-test',
               'sn1-odyssey-test', 'sgi-odyssey-lend-test',
               'sgi-kona-lend-test', 'sgi-mgras-lend-test', 'sgi-visws-lend-test']
    qtests += {t: [mach_viewer]}
  endforeach
endif

# The test viewer reads AHardwareBuffer slots.
if android_ahb
  qtests += {'display-shm-test': [libandroid],
             'sgi-gr2-test': [libandroid]}
endif

# The lend tests read the lent D3D12 buffers on a device of their own.
if host_os == 'windows'
  d3d12_viewer = declare_dependency(
    link_args: ['-ld3d12', '-ldxgi', '-ldxguid'])
  foreach t : ['sgi-odyssey-lend-test', 'sgi-kona-lend-test',
               'sgi-mgras-lend-test']
    qtests += {t: [d3d12_viewer]}
  endforeach
endif

# Makes AAudioStream_write fail once, to test the output's reconnect.
if aaudio.found()
  # tests/tcg reuses the name cc for its cross compilers.
  libdl = meson.get_compiler('c').find_library('dl')
  aaudio_inject = shared_library('aaudio-inject', 'aaudio-inject.c',
                                 dependencies: libdl,
                                 build_by_default: false)
endif

qtest_executables = {}
foreach dir : target_dirs
  if not dir.endswith('-softmmu')
    continue
  endif

  target_base = dir.split('-')[0]
  qtest_emulator = emulators['qemu-system-' + target_base]
  target_qtests = get_variable('qtests_' + target_base, []) + qtests_generic
  has_kvm = ('CONFIG_KVM' in config_all_accel and host_os == 'linux'
             and cpu == target_base and fs.exists('/dev/kvm'))

  test_deps = roms
  qtest_env = environment()
  if have_tools
    qtest_env.set('QTEST_QEMU_IMG', './qemu-img')
    test_deps += [qemu_img]
  endif
  qtest_env.set('G_TEST_DBUS_DAEMON', meson.project_source_root() / 'tests/dbus-daemon.sh')
  qtest_env.set('G_TEST_SRCDIR', meson.current_source_dir())
  qtest_env.set('QTEST_QEMU_BINARY', './qemu-system-' + target_base)
  if have_tools and have_vhost_user_blk_server
    qtest_env.set('QTEST_QEMU_STORAGE_DAEMON_BINARY', './storage-daemon/qemu-storage-daemon')
    test_deps += [qsd]
  endif
  if have_qemu_vnc
    qtest_env.set('QTEST_QEMU_VNC_BINARY', './tools/qemu-vnc/qemu-vnc')
    test_deps += [qemu_vnc]
  endif
  if is_variable('qemu_sgi_machine_init')
    qtest_env.set('QTEST_QEMU_SGI_MACHINE_INIT',
                  qemu_sgi_machine_init.full_path())
    test_deps += [qemu_sgi_machine_init]
  endif

  if is_variable('aaudio_inject') and target_base == 'mips64'
    qtest_env.set('QTEST_AAUDIO_INJECT', aaudio_inject.full_path())
    test_deps += [aaudio_inject]
  endif
  qtest_env.set('PYTHON', python.full_path())

  foreach test : target_qtests
    # Executables are shared across targets, declare them only the first time we
    # encounter them
    if not qtest_executables.has_key(test)
      src = [test + '.c']
      deps = [qemuutil, qos]
      if test in qtests
        # use a sourceset to quickly separate sources and deps
        test_ss = ss.source_set()
        test_ss.add(qtests[test])
        src += test_ss.all_sources()
        deps += test_ss.all_dependencies()
      endif
      qtest_executables += {
        test: executable(test, src, dependencies: deps)
      }
    endif

    test_args = ['--tap', '-k']

    if target_base == 'mips64' and test == 'display-shm-test' and \
       is_variable('display_conformance')
      # The suite against the device itself, on a bare machine and on Malta
      # with a VGA; its GPU rows run on the test heads' stand-in images.
      foreach name, machine : {
        'none': ['-machine', 'none'],
        'malta-vga': ['-M', 'malta', '-vga', 'none', '-device', 'VGA,romfile='],
      }
        test('qtest-mips64/display-shm-conformance-' + name,
             find_program('display-shm-conformance.sh'),
             args: [qtest_emulator.full_path(),
                    display_conformance.full_path()] + machine,
             depends: [qtest_emulator, emulator_modules, display_conformance],
             suite: ['qtest', 'qtest-mips64', 'sgi', 'sgi-qtest'],
             timeout: 300)
      endforeach
    endif

    if test == 'migration-test' and has_kvm
      test_args += ['--full']
    endif

    if target_base == 'mips64' and test == 'sn0-bridge-test'
      benchmark('sgi-bridge-dma-bench', qtest_executables[test],
                depends: [test_deps, qtest_emulator, emulator_modules],
                env: qtest_env,
                args: ['--tap', '-m', 'perf', '-p',
                       '/mips64/sn0/bridge/dma-speed'],
                protocol: 'tap', timeout: 0, suite: ['speed'])
    endif

    if target_base == 'mips64' and test == 'sgi-sonic-hdsp-test' and \
       dsp56300_jit.found()
      benchmark('sgi-sonic-hdsp-card-poll-bench', qtest_executables[test],
                depends: [test_deps, qtest_emulator, emulator_modules],
                env: qtest_env,
                args: ['--tap', '-m', 'perf', '-p',
                       '/mips64/sgi-sonic-hdsp/exact/card-wait-piece-poll-speed'],
                protocol: 'tap', timeout: 0, suite: ['speed'])
    endif

    # A slow_qtests entry is a timeout budget. It puts an upstream test in
    # the slow suite, which the quick setup leaves out, but not an SGI or
    # ia64 one: those stay in the quick setup and register their exhaustive
    # cases only under g_test_slow().
    test_suites = ['qtest', 'qtest-' + target_base] + \
                  (slow_qtests.has_key(test) and test not in sgi_qtests and
                   test not in qtests_ia64 ?
                    ['slow'] : []) + \
                  (target_base == 'mips64' and test in sgi_qtests ?
                    ['sgi', 'sgi-qtest'] : [])

    # A test with a TEST-groups.txt file beside its source runs as one test
    # per group, TEST-GROUP, which passes the binary the group's GLib paths
    # with --group-path, so its groups run at once. The binary's own name
    # then runs every case, outside the qtest suites, for a named run.
    groups = {}
    if fs.is_file(test + '-groups.txt')
      foreach line : fs.read(test + '-groups.txt').split('\n')
        words = line.split()
        if words.length() == 2 and not words[0].startswith('#')
          groups += {words[0]: groups.get(words[0], []) +
                               ['--group-path', words[1]]}
        endif
      endforeach
    endif
    foreach group, paths : groups
      test('qtest-@0@/@1@-@2@'.format(target_base, test, group),
           qtest_executables[test],
           depends: [test_deps, qtest_emulator, emulator_modules],
           env: qtest_env,
           args: test_args + paths,
           protocol: 'tap',
           # Each sgi-crime-render-test group runs a balanced slice under 410 s.
           timeout: slow_qtests.get(test + '-' + group,
                                    test == 'sgi-crime-render-test' ?
                                    410 : 60),
           priority: slow_qtests.get(test + '-' + group, 60),
           suite: test_suites)
    endforeach

    test('qtest-@0@/@1@'.format(target_base, test),
         qtest_executables[test],
         depends: [test_deps, qtest_emulator, emulator_modules],
         env: qtest_env,
         args: test_args,
         is_parallel: not test.startswith('sgi-mgras-') and
                      test != 'sgi-replay-test',
         protocol: 'tap',
         # aic7880-test, a named run only: its 435 cases took up to 685 s at
         # load 260 to 320 on 224 threads; twice that. sgi-mace-serial-dma-test
         # and sgi-vice-test: three times their slowest CI full-run duration.
         # sgi-mace-audio-test: three times the budget it exhausted.
         # sgi-mace-id-test: three times its 51.7 s slowest, rounded up.
         # sgi-crime-ram-test: three times 72.7 s, mostly set engine delays.
         timeout: {'aic7880-test': 1400, 'sgi-vice-msp-test': 330,
                   'sgi-mace-serial-dma-test': 140,
                   'sgi-mace-audio-test': 180, 'sgi-mace-id-test': 160,
                   'sgi-crime-ram-test': 220,
                   'sgi-vice-test': 150}.get(
                    test, slow_qtests.get(test, 60)),
         priority: test == 'sgi-replay-test' ? 1100 :
                   slow_qtests.get(test, 60),
         suite: groups.keys().length() > 0 ? [] : test_suites)

    # The CRIME cases again on the iris renderer (sgi-crime-engine.h), one
    # run per program: most groups' cases are all on the known list.
    if test in ['sgi-crime-render-test', 'sgi-crime-mte-test',
                'sgi-crime-legacy-test', 'sgi-crime-invalid-clear-test',
                'sgi-crime-error-test'] and have_sgi_gpu
      iris_env = qtest_env
      iris_env.set('SGI_CRIME_ENGINE', 'iris')
      test('qtest-@0@/@1@-iris'.format(target_base, test),
           qtest_executables[test],
           depends: [test_deps, qtest_emulator, emulator_modules],
           env: iris_env,
           args: test_args,
           protocol: 'tap',
           timeout: test == 'sgi-crime-render-test' ? 900 : 120,
           priority: slow_qtests.get(test, 60),
           suite: test_suites)
    endif

    # The Sonic HDSP cases again on the JIT, under x-dsp-exact and with its
    # helper threads: the plain run takes the default interpreter. Slow, so
    # the quick setup leaves them to the full run.
    if target_base == 'mips64' and test == 'sgi-sonic-hdsp-test' and \
       dsp56300_jit.found()
      foreach variant, venv : {
          'jit': {'SONIC_HDSP_ENGINE': 'jit'},
          'exact': {'SONIC_HDSP_ENGINE': 'jit', 'SONIC_HDSP_EXACT': '1'},
          'exact-workers': {'SONIC_HDSP_ENGINE': 'jit', 'SONIC_HDSP_EXACT': '1',
                            'SONIC_HDSP_WORKERS': '2'}}
        variant_env = qtest_env
        foreach k, v : venv
          variant_env.set(k, v)
        endforeach
        test('qtest-@0@/@1@-@2@'.format(target_base, test, variant),
             qtest_executables[test],
             depends: [test_deps, qtest_emulator, emulator_modules],
             env: variant_env,
             args: test_args,
             protocol: 'tap',
             timeout: slow_qtests.get(test + '-' + variant),
             priority: slow_qtests.get(test + '-' + variant),
             suite: test_suites + ['slow'])
      endforeach
    endif

    # The Sonic USP cases again on the JIT.
    if target_base == 'mips64' and test == 'sgi-sonic-usp-test' and \
       dsp56300_jit.found()
      usp_env = qtest_env
      usp_env.set('SONIC_USP_ENGINE', 'jit')
      test('qtest-@0@/@1@-jit'.format(target_base, test),
           qtest_executables[test],
           depends: [test_deps, qtest_emulator, emulator_modules],
           env: usp_env,
           args: test_args,
           protocol: 'tap',
           timeout: slow_qtests.get(test + '-jit'),
           priority: slow_qtests.get(test + '-jit'),
           suite: test_suites)
    endif
  endforeach
endforeach
