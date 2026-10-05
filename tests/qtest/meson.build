slow_qtests = {
  # The 117-case suite took 294.35s alone under debug_tcg on 2026-10-03.
  # Allow three times that duration, rounded up.
  'sgi-pci-expansion-ni-test': 900,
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
  # Complete one-wire memory reads transfer every bit through QMP, on top
  # of sn0-router-test's own register and BIST cases.
  'sn0-router-test': 400,
  # Complete one-wire reads plus module identity and migration exceed 120s.
  'sn0-module-management-test': 300,
  'qos-test': 120,
  'vmgenid-test': 610,
  # Where a note below gives a measured figure, it is that test's wall time
  # in one parallel check-qtest-mips64 run on a workstation at a load
  # average of 58 with no TIMEOUT_MULTIPLIER, and its budget is three times
  # that figure. Two of them, sn0-origin2000-test and sn1-address-map-test,
  # were killed at the budgets they had in the three runs before this one,
  # and CI does not see that only because it doubles every budget.
  #
  # These SN0 device qtests run 50-59s under TCG; the 60s default leaves no
  # headroom and they time out under CI load. Give them the 120s slow budget.
  'sn0-pi-error-test': 120,
  # Eight cases, each a guest run under TCG; one boots two nodes.
  'sn0-pi-gfx-test': 180,
  # Six cases run processors under TCG; one boots two chassis.
  'sn1-pi-gfx-test': 180,
  # 314 cases: the 74-case texture group alone took 566s. A whole
  # run passed 271 cases before the old 576s allowance expired.
  'sn1-odyssey-test': 1200,
  # The 38-case Fuel suite took 59.71s before backed clock migration
  # added two cases taking 27.99s. Keep headroom beyond the 60s default.
  'sn1-fuel-test': 180,
  # Fuel adds three migration cases. All 29 SCSI cases took 50.43s locally
  # and exceeded the 60s default under parallel CI.
  'sn1-io8-scsi-test': 180,
  # FIFO snapshots expand parallel coverage to 45 cases. It took 47.31s
  # alone and exceeded 60s alongside other device suites.
  'sn0-ioc3-parallel-test': 180,
  # Expanded DMA swap coverage starts a head for each offset and size.
  # The full 60-case Ethernet suite exceeded the 60s default.
  'sgi-ioc3-eth-test': 180,
  # The MTTCG primitives run several thread=multi TCG cases, and the R10000
  # performance test adds live migration and a stream analysis pass. Both fit
  # under 60s unloaded but need headroom under parallel CI load.
  'sn0-mttcg-test': 120,
  'sn0-r10k-perf-migration-test': 120,
  # sn0-qtest-cpu-test runs four sequential TCG cases with 30s polling
  # deadlines. Allow startup and teardown headroom beyond those 120s.
  'sn0-qtest-cpu-test': 180,
  # The KONA register suite timed out at meson's 60 s default in two of
  # three parallel runs of the KONA suites (60.24 s and 60.30 s).
  'sn0-origin2000-kona-test': 120,
  # The KONA bring-up suite starts a machine for most cases. On the
  # one-node machine it ran 17-47 s beside the other KONA suites.
  'sn0-origin2000-kona-bringup-test': 120,
  # The KONA video suite starts a machine for most cases. On the
  # one-node machine it ran 16-48 s beside the other KONA suites.
  'sn0-origin2000-kona-video-test': 120,
  # The KONA scanout suite took 32-33 s of the 60 s default in parallel
  # runs and carries several migrations.
  'sn0-origin2000-kona-scanout-test': 120,
  # The KONA glyph suite took 40 s of the 60 s default alongside the other
  # KONA suites and carries three migrations.
  'sn0-origin2000-kona-glyph-test': 120,
  # The KONA context suite starts a machine for each case and carries
  # three migrations. On the one-node machine it ran 16-40 s beside the
  # other KONA suites.
  'sn0-origin2000-kona-context-test': 120,
  # The KONA GL suite draws through the shared rasterizer and carries a
  # migration; it shares one single-node machine between its other cases.
  'sn0-origin2000-kona-gl-test': 120,
  # Texture framing covers every partial header and payload migration.
  # The 120 s budget expired during the eleventh of 168 new positions.
  'sn0-origin2000-kona-3d-test': 900,
  # Complete pixel contracts took 165.72 s beside the fill suite.
  # Allow three times that observed duration for the expanded copy cases.
  'sn0-origin2000-kona-pixel-test': 500,
  # Complete fill contracts took 149.27 s beside the pixel suite.
  # Round three times that observed duration up to 450 seconds.
  'sn0-origin2000-kona-fill-test': 450,
  # The KONA X image DMA suite starts a logged machine for each case and
  # reads back a 256 by 256 image's rows one pixel at a time.
  'sn0-origin2000-kona-xdma-test': 120,
  # The full 32-reset run took 265s under load. Keep headroom for all cycles.
  'sn0-warm-reset-test': 600,
  # IOC3 shares one machine across every case that wants a plain origin200
  # and starts its own for the rest. Measured 58.74s.
  'sn0-ioc3-test': 180,
  # The 104 Octane cases measured 61.19s under host load.
  'octane-test': 180,
  # The Hub's cases share one machine, but the file's time is mostly its
  # multi-processor rendezvous cases, which run a real guest under TCG and
  # do not get faster for sharing anything. Measured 138.14s.
  'sn0-hub-test': 415,
  # Routed acceptance was killed at a 120s ceiling in every parallel run
  # before this budget was raised. Measured 114.90s at 27 cases; merging in
  # the outgoing-hub-io and xio-owner cases added three more
  # private-launch boots (30 total) and measured 115.09s under the same
  # parallel CI load, so keep the same three-times-measured budget.
  'sn0-origin2000-test': 350,
  # The migration suite runs fifteen sequential cases, each a pair of QEMU
  # processes because a destination cannot share its source's. Its
  # intentional corrupt-ELSC-stream case starts a third. Measured 58.27s
  # with twenty cases.
  'sn0-migration-test': 180,
  # Sixteen machine configurations, each a migrated source and destination
  # pair. Measured 53.56s alone under debug_tcg on 2026-10-04, and 85-106s
  # on a host at load average 100 (three runs alone, one four-way
  # parallel). Allow about three times the loaded figure.
  'sgi-migration-roundtrip-test': 300,
  # 36 cases on Octane and Octane2 machines. Measured 30.90s alone on
  # 2026-10-04, and killed at the 60s default when nine suites ran in
  # parallel at host load average about 95. Allow three times 60s.
  'octane-mgras-test': 180,
  # The 59 RTC storage and register cases measured 49.02s alone.
  # Three times that leaves room for the repeated QEMU launches under load.
  'sn0-ds1685-test': 150,
  # Nine dual-node startups took 48.80s; seven cases consumed 52.41s
  # in parallel CI before the final migration hit the 60s default.
  'sn0-fabric-test': 150,
  # Tigon reached 60.10s in the same loaded run without a failed assertion.
  'sn0-tigon-test': 120,
  # Bridge was the fourth most killed test in CI over Aug 30 - Sep 3, with
  # 20 timeout kills at what was then a 120s ceiling and zero failing
  # subtests. It now shares one machine across the cases that want no card
  # in any slot, plus the widget-addressing and PIO-translated-window cases
  # folded in later, each on its own private launch. Measured 50.70s for
  # 88 subtests.
  'sn0-bridge-test': 160,
  # sn0-ioc3-serial-test itself finishes in 7-17s, but its own socket read/accept
  # deadline is 120s to tolerate scheduling delay (see
  # tests/qtest/sn0-ioc3-serial-test.c). This budget has to exceed that deadline,
  # not equal it: a stalled socket reaches both at the same instant, and whichever
  # wins decides whether the run reports which socket stalled or just says the
  # binary was killed. Leave room for the deadline to fire and the test to report.
  'sn0-ioc3-serial-test': 240,
  # sn0-elsc-test's AUX socket-accept deadline is likewise 120s (see
  # tests/qtest/sn0-elsc-test.c), and needs the same headroom above it for the
  # same reason.
  'sn0-elsc-test': 240,
  # sn0-isp12160-test holds a read behind a block filter in each recovery case,
  # so its runtime tracks host load: 75.9s measured at a load average near 90,
  # against meson's 60s default, and a timeout kill was seen there. The backlog,
  # recovery and unplug cases added later hold reads the same way, and the whole
  # suite then measured between 45s and 108s across repeated runs on a
  # workstation that was also building and testing other trees. 180s leaves that
  # spread the same room the 120s left the figure it was set from.
  'sn0-isp12160-test': 180,
  # sn1-address-map-test had no entry here, so it ran on the 60s default and
  # was killed at it in every parallel run before this entry existed.
  # Measured 54.23s at 53 cases; merging in the io8-ioc3 transceiver, mac
  # record and migration cases (six more, several starting their own QEMU
  # processes) raised a standalone measurement to 91.75s at 59 cases, so
  # keep the same three-times-measured budget.
  'sn1-address-map-test': 280,
  # sn1-cross-node-test starts the two-chassis machine for each of its
  # thirteen cases. Measured 27.53s beside two other suites at host load
  # 60; allow three times that, rounded up.
  'sn1-cross-node-test': 90,
  # sn1-presence-test boots the four processors for each of its twelve
  # cases, and its three silent-partner cases each wait out the model's 2 s
  # park bound. Measured 75.33s alone; allow three times that, rounded up.
  'sn1-presence-test': 240,
  # The merged 75-case MD file measured 79.48s alone under a 136 host load.
  # Its 60s default timed out during a six-test run. Allow three times that.
  'sn1-bedrock-md-test': 240,
  # sn1-directory-state-test boots two or four processors for each of its
  # twenty-three cases, one of them twice around a snapshot. Measured 22s
  # alone, and past the 60s default beside other suites; allow 240s.
  'sn1-directory-state-test': 240,
  # sn1-bedrock-flash-test rewrites a whole 64 KiB sector one flash word at a
  # time, which is four qtest round trips per word, and starts eight further
  # QEMU processes for the rejection and migration cases.
  'sn1-bedrock-flash-test': 180,
  # The MGRAS cases are split by area so that no one binary approaches the
  # runner's cap and the areas run in parallel. The register cases share one
  # machine per binary; the migration cases start a source and a destination
  # of their own each.
  'sgi-mgras-board-test': 600,
  'sgi-mgras-fifo-test': 300,
  'sgi-mgras-gl-test': 600,
  'sgi-mgras-gl-draw-test': 300,
  'sgi-mgras-pixels-test': 300,
  'sgi-mgras-texture-test': 900,
  'sgi-mgras-migration-test': 600,
  'sgi-mgras-migration-gl-test': 600,
  'sgi-mgras-migration-glstate-test': 600,
  'sgi-mgras-irq-test': 300,
  # Two machines, one per BaseIO preset, serve the whole file, but each is a
  # four-node module with eight processors and 256 MB and the timekeeper
  # repair-store loop resets one of them once per processor. It has grown
  # past the measurement above: alone on this host, at a load average of
  # 120-155 -- well above the load of 58 the rest of this table was set
  # from -- 3 runs measured 273.64s-361.37s, and it was already hitting
  # this budget at an ordinary load of 65 (85-112s alone). Budget three
  # times the highest of those three loaded runs.
  'sn0-baseio-test': 1090,
  # The BCM570x drives ninety-nine cases, nearly all of them on a machine of
  # their own with a socket or user-mode backend behind the card, and eight of
  # them migrate, which is a second process each. Measured 44.99s.
  'bcm570x-test': 135,
  # The flash file gained the chip's read-array and read-only cases, each
  # starting a four-node Origin 2000 with four backing files. Measured 44.75s,
  # and killed at the 60s default in a parallel run of the whole suite.
  'sn0-origin2000-pflash-test': 135,
  # Neither of these changed, but both were killed at the 60s default once the
  # four card tests joined this suite and its parallel load went up. They are
  # far more load-sensitive than their own work suggests: 34s and 36s with
  # nothing else running, and 153.68s for sn-builder-test with four other
  # tests in flight. Budget three times the loaded figure, the way the rest of
  # this table does.
  'sgi-replay-test': 330,
  'sn-builder-test': 460,
  # Fourteen machines, one per chassis and node count, and eight refused
  # launches: 28.65s with nothing else running. Budget four times that for
  # the parallel suite's load.
  'sn-node-population-test': 120,
  # The shoehorn's card-behind-a-plain-expansion-board and card-behind-the
  # catalogue-placed-board cases each start their own machine. 5 runs
  # measured 27.05s-55.74s, and a sixth run at the same load was killed at
  # the 60s default, timing out at 60.68s. Budget three times the highest
  # completed run.
  # The dual-serial card's four cases took it to 13; one loaded run took
  # 130.77s. Budget three times that.
  'sn0-pci-shoehorn-test': 390,
  # The carrier's three cases -- widget liveness, a card in each slot, and
  # the refused fourth slot -- each start their own machine. 3 runs
  # measured 32.23s-57.39s, close enough to the 60s default that a slower
  # run would time out. Budget three times the highest measured run.
  'sn0-pci-carrier-test': 180,
  # Thirteen cases, each starting its own machine.
  'sn0-menet-test': 180,
  # Eleven cases, each starting its own machine; budgeted like the MENET's.
  'sn0-mscsi-test': 180,
  # Sixteen cases, each starting its own machine. 50.58s alone after the
  # MENET record case joined; run beside two other SN0 suites it was killed
  # at the 60s default with seven cases done. Budget three times the
  # measured solo run until a loaded run completes.
  'sn0-bridge-identity-test': 160,
}

qtest_priorities = {
  # Keep Fuel's scheduling order unchanged by its larger clock-test budget.
  'sn1-fuel-test': 60,
  # Preserve the SCSI and parallel suites' order when enlarging their budgets.
  'sn1-io8-scsi-test': 60,
  'sn0-ioc3-parallel-test': 60,
  'sn0-fabric-test': 60,
  # Enlarging the pixel budget must not promote it ahead of other suites.
  'sn0-origin2000-kona-pixel-test': 60,
  # Keep the fill suite's scheduling order independent of its larger budget.
  'sn0-origin2000-kona-fill-test': 60,
  # Keep the Hub suite's scheduling order independent of its larger budget.
  'sn0-hub-test': 240,
  # These four-vCPU MTTCG tests need longer timeouts, but promoting them with
  # long SN0 device suites causes host contention and unrelated timeouts.
  'sn0-qtest-cpu-test': 60,
  'sn0-warm-reset-test': 60,
}

qtests_generic = [
  'cdrom-test',
  'device-introspect-test',
  'machine-none-test',
  'qmp-test',
  'qmp-cmd-test',
  'qom-test',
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

qtests_pci = \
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
  (config_all_devices.has_key('CONFIG_I440FX') ? ['ide-test'] : []) +                       \
  (config_all_devices.has_key('CONFIG_I440FX') ? ['numa-test'] : []) +                      \
  (config_all_devices.has_key('CONFIG_I440FX') ? ['test-x86-cpuid-compat'] : []) +          \
  (config_all_devices.has_key('CONFIG_ISA_TESTDEV') ? ['endianness-test'] : []) +           \
  ['boot-serial-test'] + \
  (config_all_devices.has_key('CONFIG_ISA_IPMI_KCS') ? ['ipmi-kcs-test'] : []) +            \
  (host_os == 'linux' and                                                                  \
   config_all_devices.has_key('CONFIG_ISA_IPMI_BT') and
   config_all_devices.has_key('CONFIG_IPMI_EXTERN') ? ['ipmi-bt-test'] : []) +              \
  (config_all_devices.has_key('CONFIG_WDT_IB700') ? ['wdt_ib700-test'] : []) +              \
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
  qtests_filter

qtests_microblaze = ['boot-serial-test'] + \
  qtests_filter

qtests_mips = \
  qtests_filter + \
  (config_all_devices.has_key('CONFIG_ISA_TESTDEV') ? ['endianness-test'] : []) +            \
  (config_all_devices.has_key('CONFIG_VGA') ? ['display-vga-test'] : [])

qtests_mipsel = qtests_mips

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
    ['sn1-xbridge-chip-test', 'sn1-xbridge-xbow-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-xbridge-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_XIO_TEST_TARGET')
  sn1_xbridge_qtests = []
elif not config_all_devices.has_key('CONFIG_SGI_BRIDGE_DMA_TEST')
  sn1_xbridge_qtests = ['sn1-xbridge-xbow-test']
elif not config_all_devices.has_key('CONFIG_PCI_BRIDGE') or \
     not config_all_devices.has_key('CONFIG_SGI_IOMMU_NOTIFIER_TEST') or \
     not config_all_devices.has_key('CONFIG_IOMMU_TESTDEV')
  sn1_xbridge_qtests = ['sn1-xbridge-chip-test',
                        'sn1-xbridge-xbow-test']
endif

sn1_pci_expansion_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_BOARD_TEST') and
   config_all_devices.has_key('CONFIG_IOMMU_TESTDEV') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-pci-expansion-module-test', 'sgi-pci-expansion-ni-test'] : [])

sn0_mgras_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_SN0') ?
    ['sgi-mgras-board-test', 'sgi-mgras-fifo-test',
     'sgi-mgras-gl-test', 'sgi-mgras-gl-draw-test',
     'sgi-mgras-pixels-test',
     'sgi-mgras-texture-test', 'sgi-mgras-migration-test',
     'sgi-mgras-migration-gl-test', 'sgi-mgras-migration-glstate-test',
     'sgi-mgras-irq-test',
     'sgi-replay-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_MGRAS')
  sn0_mgras_qtests = []
endif

# The Crossbow qtest builds its own populated switch out of test-only
# XIO endpoints.  Keep the registration under the machine guard, then
# omit it where that fixture is not present in a minimal device build.
sn0_xbow_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_SN0') ? ['sn0-xbow-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_XIO_TEST_TARGET')
  sn0_xbow_qtests = []
endif

sn0_router_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_SN0') ?
    ['sn0-router-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_ROUTER_TEST')
  sn0_router_qtests = []
endif

sn0_xbow_transport_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_SN0') ?
    ['sn0-xbow-transport-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_XBOW_TRANSPORT_TEST')
  sn0_xbow_transport_qtests = []
endif

# sgi-baseio's presets, sgi-pci-expansion, and the XIO board base class
# share this file: none of them has a machine of its own yet, so each
# needs only its own test fixture guard rather than SGI_SN0/SGI_SN1, and
# the merged file needs both guards since it exercises fixtures built
# under each.
sgi_board_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_BOARD_TEST') and
   config_all_devices.has_key('CONFIG_SGI_XIO_BOARD_TEST') ?
    ['sgi-board-test'] : [])

# Cards that ship behind a Bridge, on the libqos head: one Bridge and the
# memory a card transfers into, under -M none.  Each card carries its own
# device guard; drop the lot if the head's two devices are not configured.
sgi_bridge_card_qtests = \
  (config_all_devices.has_key('CONFIG_TIGON') ? ['tigon-test'] : []) + \
  (config_all_devices.has_key('CONFIG_XFRAME_PCI') ? ['xframe-test'] : []) + \
  (config_all_devices.has_key('CONFIG_BCM570X') ? ['bcm570x-test'] : []) + \
  (slirp.found() and config_all_devices.has_key('CONFIG_SGI_IOC3') ?
    ['sgi-ioc3-eth-test'] : [])
if not config_all_devices.has_key('CONFIG_SGI_BRIDGE') or \
   not config_all_devices.has_key('CONFIG_SGI_XIO_TEST_TARGET')
  sgi_bridge_card_qtests = []
endif

# The Origin 200 is a 64-bit machine, so its tests cannot be shared with the
# 32-bit mips targets, where the machine does not exist.
sn1_board_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_BIC_BOARD_INTERFACE') and
   config_all_devices.has_key('CONFIG_TEST_DEVICES') ?
    ['sgi-bic-board-interface-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_L1') ?
    ['sn1-l1-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_BEDROCK_MD') ?
    ['sn1-bedrock-md-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_COMMAND_PORT_TEST') ?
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
  (config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-address-map-test', 'sn1-cross-node-test',
     'sn1-cpu-identity-test', 'sn1-directory-state-test',
     'sn1-presence-test', 'sn1-system-request-test',
     'sn1-io8-scsi-test', 'sn1-warm-reset-test',
     'sn1-pi-gfx-test', 'sn1-fuel-test', 'sn1-fuel-usb-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_ODYSSEY') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-fuel-vpro-test'] : [])

sn0_machine_qtests = \
  (config_all_devices.has_key('CONFIG_SGI_SN0') ? ['sn0-mttcg-test',
                                                   'sn0-forward-progress-test',
                                                   'sn0-r10k-test',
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
                                                   'psitech-rad4-test',
                                                   'psitech-rad1-test',
                                                   'sn0-hub-test',
                                                   'sn0-pi-error-test',
                                                   'sn0-pi-gfx-test',
                                                   'sn0-pi-link-test',
                                                   'sn0-i2c-test',
                                                   'sn0-elsc-test',
                                                   'sn0-widget-decode-test',
                                                   'sn0-bridge-invalid-addr-test',
                                                   'sn0-bridge-master-timeout-test',
                                                   'sgi-bridge-bus-test',
                                                   'sn0-bridge-flash-test',
                                                   'sn0-origin2000-test',
                                                   'sn0-baseio-test',
                                                   'sn0-bridge-identity-test',
                                                   'sn0-module-management-test',
                                                   'sn0-origin2000-pflash-test',
                                                   'sn0-cross-node-test',
                                                   'sn0-smp-rendezvous-test',
                                                   'sn0-warm-reset-test',
                                                   'sn0-migration-test',
                                                   'sgi-migration-roundtrip-test',
                                                   'sn0-snapshot-test',
                                                   'sn0-ds1685-test',
                                                   'sn0-fabric-test',
                                                   'sn0-qtest-cpu-test',
                                                   'sgi-debug-tools-test',
                                                   'sn-builder-test',
                                                   'sn-node-population-test',
                                                   'sn0-pci-shoehorn-test',
                                                   'sn0-pci-carrier-test',
                                                   'sn0-menet-test',
                                                   'sn0-mscsi-test',
                                                   'sn0-gigachannel-test',
                                                   'sn0-origin2000-kona-test',
                                                   'sn0-origin2000-kona-textport-test',
                                                   'sn0-origin2000-kona-dma-test',
                                                   'sn0-origin2000-kona-bringup-test',
                                                   'sn0-origin2000-kona-video-test',
                                                   'sn0-origin2000-kona-scanout-test',
                                                   'sn0-origin2000-kona-fill-test',
                                                   'sn0-origin2000-kona-pixel-test',
                                                   'sn0-origin2000-kona-glyph-test',
                                                   'sn0-origin2000-kona-context-test',
                                                   'sn0-origin2000-kona-gl-test',
                                                   'sn0-origin2000-kona-3d-test',
                                                   'sn0-origin2000-kona-xdma-test',
                                                   'sn0-origin2000-kona-pi-credit-test',
                                                   'sn0-onyx2-test',
                                                   'sn0-display-heads-test'] : [])

sgi_qtests = \
  ['ds1742-test'] + \
  (config_all_devices.has_key('CONFIG_SGI_HEART_XTALK_TEST') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['sgi-heart-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') ?
    ['sgi-heart-cpu-test', 'r10000-identity-test', 'ics1890-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') and
   config_all_devices.has_key('CONFIG_MEMORY_TRANSACTION_TEST') ?
    ['octane-test', 'octane-mgras-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_OCTANE') ?
    ['octane-vpro-test'] : []) + \
  sn0_router_qtests + \
  sn0_ohci_qtests + \
  sgi_bridge_card_qtests + \
  sn1_board_qtests + \
  sn0_machine_qtests + \
  (config_all_devices.has_key('CONFIG_SGI_SN0') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn-promdata-window-test'] : []) + \
  (config_all_devices.has_key('CONFIG_SGI_ODYSSEY') and
   config_all_devices.has_key('CONFIG_SGI_SN1') ?
    ['sn1-odyssey-test', 'sn1-odyssey-query-test'] : []) + \
  sn0_xbow_qtests + \
  sn0_xbow_transport_qtests + \
  sn1_xbridge_qtests + \
  sn1_pci_expansion_qtests + \
  sn0_mgras_qtests + \
  sgi_board_qtests + \
  (config_all_devices.has_key('CONFIG_SGI_KONA') and
   config_all_devices.has_key('CONFIG_TEST_DEVICES') ?
    ['sgi-kona-read-defense-test'] : [])

qtests_mips64 = qtests_mips + sgi_qtests

qtests_mips64el = qtests_mips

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
  'qlogic-isp-test.c',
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

    if test == 'migration-test' and has_kvm
      test_args += ['--full']
    endif

    if target_base == 'mips64' and test == 'sn0-bridge-test'
      benchmark('sgi-bridge-dma-bench', qtest_executables[test],
                depends: [test_deps, qtest_emulator, emulator_modules],
                env: qtest_env,
                args: ['--tap', '-m', 'perf', '-p',
                       '/mips64/sn0/bridge/dma-buffer-speed'],
                protocol: 'tap', timeout: 0, suite: ['speed'])
    endif

    # A slow_qtests entry is a timeout budget. It puts an upstream test in
    # the slow suite, which the quick setup leaves out, but not an SGI one:
    # those stay in the quick setup and register their exhaustive cases
    # only under g_test_slow().
    test('qtest-@0@/@1@'.format(target_base, test),
         qtest_executables[test],
         depends: [test_deps, qtest_emulator, emulator_modules],
         env: qtest_env,
         args: test_args,
         protocol: 'tap',
         timeout: slow_qtests.get(test, 60),
         priority: qtest_priorities.get(test, slow_qtests.get(test, 60)),
         suite: ['qtest', 'qtest-' + target_base] +
                (slow_qtests.has_key(test) and test not in sgi_qtests ?
                  ['slow'] : []) +
                (target_base == 'mips64' and test in sgi_qtests ?
                  ['sgi', 'sgi-qtest'] : []))
  endforeach
endforeach
