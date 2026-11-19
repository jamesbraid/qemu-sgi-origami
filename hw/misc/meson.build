system_ss.add(when: 'CONFIG_APPLESMC', if_true: files('applesmc.c'))

system_ss.add(when: 'CONFIG_EDU', if_true: files('edu.c'))
system_ss.add(when: 'CONFIG_MEMORY_BUFFER_TESTDEV',
              if_true: files('memory-buffer-testdev.c'))
system_ss.add(when: 'CONFIG_FW_CFG_DMA', if_true: files('vmcoreinfo.c'))
system_ss.add(when: 'CONFIG_ISA_DEBUG', if_true: files('debugexit.c'))
system_ss.add(when: 'CONFIG_ISA_TESTDEV', if_true: files('pc-testdev.c'))
system_ss.add(when: 'CONFIG_PCI_TESTDEV', if_true: files('pci-testdev.c'))
system_ss.add(when: 'CONFIG_IOMMU_TESTDEV', if_true: files('iommu-testdev.c'))
system_ss.add(when: 'CONFIG_UNIMP', if_true: files('unimp.c'))
system_ss.add(when: 'CONFIG_EMPTY_SLOT', if_true: files('empty_slot.c'))
system_ss.add(when: 'CONFIG_LED', if_true: files('led.c'))
system_ss.add(when: 'CONFIG_PVPANIC_COMMON', if_true: files('pvpanic.c'))

# ARM devices
system_ss.add(when: 'CONFIG_PL310', if_true: files('arm_l2x0.c'))
system_ss.add(when: 'CONFIG_INTEGRATOR_DEBUG', if_true: files('arm_integrator_debug.c'))
system_ss.add(when: 'CONFIG_A9SCU', if_true: files('a9scu.c'))
system_ss.add(when: 'CONFIG_ARM11SCU', if_true: files('arm11scu.c'))

system_ss.add(when: 'CONFIG_ARM_V7M', if_true: files('armv7m_ras.c'))

# Mac devices
system_ss.add(when: 'CONFIG_MOS6522', if_true: files('mos6522.c'))
stub_ss.add(files('mos6522-stub.c'))
system_ss.add(when: 'CONFIG_DJMEMC', if_true: files('djmemc.c'))
system_ss.add(when: 'CONFIG_IOSB', if_true: files('iosb.c'))

# virt devices
system_ss.add(when: 'CONFIG_VIRT_CTRL', if_true: files('virt_ctrl.c'))

# RISC-V devices
system_ss.add(when: 'CONFIG_K230', if_true: files('k230_ddr.c'))
system_ss.add(when: 'CONFIG_MCHP_PFSOC_DMC', if_true: files('mchp_pfsoc_dmc.c'))
system_ss.add(when: 'CONFIG_MCHP_PFSOC_IOSCB', if_true: files('mchp_pfsoc_ioscb.c'))
system_ss.add(when: 'CONFIG_MCHP_PFSOC_SYSREG', if_true: files('mchp_pfsoc_sysreg.c'))
system_ss.add(when: 'CONFIG_SGI_ELSC', if_true: files('sgi-elsc.c'))
system_ss.add(when: 'CONFIG_SGI_O2000_MODULE_MGMT',
              if_true: files('sgi-sn0-module-management.c'))
system_ss.add(when: 'CONFIG_SGI_HUB', if_true: files('sgi-hub.c'))
system_ss.add(when: 'CONFIG_SGI_PIO_FORWARD', if_true: files('sgi-pio-forward.c'))
system_ss.add(when: 'CONFIG_SGI_BOARD_RECORD',
              if_true: files('sgi-board-record.c'))
system_ss.add(when: 'CONFIG_SGI_IOC3', if_true: files('sgi-ioc3.c'))
system_ss.add(when: 'CONFIG_SGI_IOC4', if_true: files('sgi-ioc4.c'))
system_ss.add(when: 'CONFIG_SGI_SONIC_HDSP',
              if_true: files('sgi-sonic-hdsp.c', 'sgi-sonic-hdsp-iop.c',
                             'sgi-sonic-hdsp-dsp.c', 'sgi-sonic-ada8824.c'))
system_ss.add(when: ['CONFIG_SGI_SONIC_HDSP', dsp56300_jit],
              if_true: [dsp56300_jit, files('sgi-sonic-hdsp-jit.c')])
system_ss.add(when: 'CONFIG_SGI_ROUTER', if_true: files('sgi-router.c'))
system_ss.add(when: 'CONFIG_SGI_SN1_ROUTER', if_true: files('sgi-sn1-router.c'))
system_ss.add(when: 'CONFIG_SGI_SN1_ROUTER_TEST', if_true: files('sgi-sn1-router-test.c'))
system_ss.add(when: 'CONFIG_SGI_XBOW', if_true: files('sgi-xbow.c'))
system_ss.add(when: 'CONFIG_SGI_XBRIDGE_XBOW', if_true: files('sgi-xbridge-xbow.c'))
system_ss.add(when: 'CONFIG_SGI_XIO_PORT',
              if_true: files('sgi-xio-port.c', 'sgi-xio-widget.c'))
system_ss.add(when: 'CONFIG_SGI_XIO_LINK', if_true: files('sgi-xio-link.c'))
system_ss.add(when: 'CONFIG_SGI_ODYSSEY',
              if_true: files('sgi-odyssey-publish.c'))
# The board is the shared VPro engine, which is Rust.
system_ss.add(when: ['CONFIG_SGI_ODYSSEY', sgi_gpu_dep],
              if_true: [files('sgi-odyssey.c'), sgi_gpu_dep])
system_ss.add(when: 'CONFIG_SGI_MGRAS',
              if_true: files('sgi-mgras.c', 'sgi-mgras-raster.c',
                             'sgi-mgras-display.c', 'sgi-mgras-gl.c',
                             'sgi-mgras-texture.c', 'sgi-mgras-gpu.c'))
system_ss.add(when: 'CONFIG_SGI_GALILEO',
              if_true: files('sgi-galileo.c'))
system_ss.add(when: 'CONFIG_SGI_DIVO', if_true: files('sgi-divo.c'))
system_ss.add(when: 'CONFIG_SGI_XT_DIGVID', if_true: files('sgi-xt-digvid.c'))
system_ss.add(when: 'CONFIG_SGI_KONA',
              if_true: files('sgi-kona.c', 'sgi-kona-flash-image.c'))
system_ss.add(when: 'CONFIG_SGI_KONA', if_true: files('sgi-kona-texture.c'))
system_ss.add(when: 'CONFIG_SGI_KONA', if_true: files('sgi-kona-gl-decode.c'))
system_ss.add(when: 'CONFIG_SGI_KONA', if_true: files('sgi-kona-dma.c'))
system_ss.add(when: 'CONFIG_SGI_KONA', if_true: files('sgi-kona-gpu.c'))
system_ss.add(when: 'CONFIG_SGI_KONA', if_true: files('sgi-kona-record.c'))
system_ss.add(when: 'CONFIG_SGI_KONA',
              if_true: files('sgi-kona-mesa-provider.c'))
system_ss.add(when: 'CONFIG_SIFIVE_TEST', if_true: files('sifive_test.c'))
system_ss.add(when: 'CONFIG_SIFIVE_E_PRCI', if_true: files('sifive_e_prci.c'))
system_ss.add(when: 'CONFIG_SIFIVE_E_AON', if_true: files('sifive_e_aon.c'))
system_ss.add(when: 'CONFIG_SIFIVE_U_OTP', if_true: files('sifive_u_otp.c'))
system_ss.add(when: 'CONFIG_SIFIVE_U_PRCI', if_true: files('sifive_u_prci.c'))
system_ss.add(when: 'CONFIG_K230_DECOMP_GZIP', if_true: files('k230_decomp_gzip.c'))
system_ss.add(when: 'CONFIG_SOPHGO_CV1800B_CLK', if_true: files('cv1800b_clk.c'))
system_ss.add(when: 'CONFIG_TENSTORRENT', if_true: files('tt_atlantis_prcm.c'))

subdir('macio')

# ivshmem devices
system_ss.add(when: 'CONFIG_IVSHMEM_DEVICE', if_true: files('ivshmem-pci.c'))
system_ss.add(when: 'CONFIG_IVSHMEM_FLAT_DEVICE', if_true: files('ivshmem-flat.c'))

system_ss.add(when: 'CONFIG_ALLWINNER_SRAMC', if_true: files('allwinner-sramc.c'))
system_ss.add(when: 'CONFIG_ALLWINNER_A10_CCM', if_true: files('allwinner-a10-ccm.c'))
system_ss.add(when: 'CONFIG_ALLWINNER_A10_DRAMC', if_true: files('allwinner-a10-dramc.c'))
system_ss.add(when: 'CONFIG_ALLWINNER_H3', if_true: files('allwinner-h3-ccu.c'))
system_ss.add(when: 'CONFIG_ALLWINNER_H3', if_true: files('allwinner-cpucfg.c'))
system_ss.add(when: 'CONFIG_ALLWINNER_H3', if_true: files('allwinner-h3-dramc.c'))
system_ss.add(when: 'CONFIG_ALLWINNER_H3', if_true: files('allwinner-h3-sysctrl.c'))
system_ss.add(when: 'CONFIG_ALLWINNER_H3', if_true: files('allwinner-sid.c'))
system_ss.add(when: 'CONFIG_ALLWINNER_R40', if_true: files('allwinner-r40-ccu.c'))
system_ss.add(when: 'CONFIG_ALLWINNER_R40', if_true: files('allwinner-r40-dramc.c'))
system_ss.add(when: 'CONFIG_AXP2XX_PMU', if_true: files('axp2xx.c'))
system_ss.add(when: 'CONFIG_REALVIEW', if_true: files('arm_sysctl.c'))
system_ss.add(when: 'CONFIG_ECCMEMCTL', if_true: files('eccmemctl.c'))
system_ss.add(when: 'CONFIG_EXYNOS4', if_true: files('exynos4210_pmu.c', 'exynos4210_clk.c', 'exynos4210_rng.c'))
system_ss.add(when: 'CONFIG_FSL_IMX25_CCM', if_true: files('imx25_ccm.c'))
system_ss.add(when: 'CONFIG_FSL_IMX31_CCM', if_true: files('imx31_ccm.c'))
system_ss.add(when: 'CONFIG_FSL_IMX6_CCM', if_true: files('imx6_ccm.c'))
system_ss.add(when: 'CONFIG_FSL_IMX6_SRC', if_true: files('imx6_src.c'))
system_ss.add(when: 'CONFIG_FSL_IMX6UL_CCM', if_true: files('imx6ul_ccm.c'))
system_ss.add(when: 'CONFIG_FSL_IMX7_CCM', if_true: files('imx7_ccm.c'))
system_ss.add(when: 'CONFIG_FSL_IMX7_GPR', if_true: files('imx7_gpr.c'))
system_ss.add(when: 'CONFIG_FSL_IMX7_SNVS', if_true: files('imx7_snvs.c'))
system_ss.add(when: 'CONFIG_FSL_IMX7_SRC', if_true: files('imx7_src.c'))
system_ss.add(when: 'CONFIG_FSL_IMX8MP_ANALOG', if_true: files('imx8mp_analog.c'))
system_ss.add(when: 'CONFIG_FSL_IMX8MP_CCM', if_true: files('imx8mp_ccm.c'))
system_ss.add(when: 'CONFIG_IMX_CCM', if_true: files('imx_ccm.c'))
system_ss.add(when: 'CONFIG_IMX_RNG', if_true: files('imx_rngc.c'))
system_ss.add(when: 'CONFIG_MAX78000_AES', if_true: files('max78000_aes.c'))
system_ss.add(when: 'CONFIG_MAX78000_GCR', if_true: files('max78000_gcr.c'))
system_ss.add(when: 'CONFIG_MAX78000_ICC', if_true: files('max78000_icc.c'))
system_ss.add(when: 'CONFIG_MAX78000_TRNG', if_true: files('max78000_trng.c'))
system_ss.add(when: 'CONFIG_NPCM7XX', if_true: files(
  'npcm_clk.c',
  'npcm_gcr.c',
  'npcm7xx_mft.c',
  'npcm7xx_pwm.c',
  'npcm7xx_rng.c',
))
system_ss.add(when: 'CONFIG_OMAP', if_true: files(
  'omap_clk.c',
))
system_ss.add(when: 'CONFIG_RASPI', if_true: files(
  'bcm2835_mbox.c',
  'bcm2835_mphi.c',
  'bcm2835_property.c',
  'bcm2835_rng.c',
  'bcm2835_thermal.c',
  'bcm2835_cprman.c',
  'bcm2835_powermgt.c',
  'bcm2838_rng200.c',
  'bcm2838_thermal.c',
))
system_ss.add(when: 'CONFIG_SLAVIO', if_true: files('slavio_misc.c'))
system_ss.add(when: 'CONFIG_ZYNQ', if_true: files('zynq_slcr.c'))
system_ss.add(when: 'CONFIG_XLNX_ZYNQ_DDRC', if_true: files('xlnx-zynq-ddrc.c'))
system_ss.add(when: 'CONFIG_XLNX_ZYNQMP_ARM', if_true: files('xlnx-zynqmp-crf.c'))
system_ss.add(when: 'CONFIG_XLNX_ZYNQMP_ARM', if_true: files('xlnx-zynqmp-apu-ctrl.c'))
system_ss.add(when: 'CONFIG_XLNX_VERSAL', if_true: files(
  'xlnx-versal-crl.c',
  'xlnx-versal-xramc.c',
  'xlnx-versal-pmc-iou-slcr.c',
  'xlnx-versal-cfu.c',
  'xlnx-cfi-if.c',
  'xlnx-versal-cframe-reg.c',
))
system_ss.add(when: 'CONFIG_XLNX_VERSAL_TRNG', if_true: files(
  'xlnx-versal-trng.c',
))
system_ss.add(when: 'CONFIG_STM32_RCC', if_true: files('stm32_rcc.c'))
system_ss.add(when: 'CONFIG_STM32F2XX_SYSCFG', if_true: files('stm32f2xx_syscfg.c'))
system_ss.add(when: 'CONFIG_STM32F4XX_SYSCFG', if_true: files('stm32f4xx_syscfg.c'))
system_ss.add(when: 'CONFIG_STM32F4XX_EXTI', if_true: files('stm32f4xx_exti.c'))
system_ss.add(when: 'CONFIG_STM32L4X5_EXTI', if_true: files('stm32l4x5_exti.c'))
system_ss.add(when: 'CONFIG_STM32L4X5_SYSCFG', if_true: files('stm32l4x5_syscfg.c'))
system_ss.add(when: 'CONFIG_STM32L4X5_RCC', if_true: files('stm32l4x5_rcc.c'))
system_ss.add(when: 'CONFIG_MPS2_FPGAIO', if_true: files('mps2-fpgaio.c'))
system_ss.add(when: 'CONFIG_MPS2_SCC', if_true: files('mps2-scc.c'))

system_ss.add(when: 'CONFIG_TZ_MPC', if_true: files('tz-mpc.c'))
system_ss.add(when: 'CONFIG_TZ_MSC', if_true: files('tz-msc.c'))
system_ss.add(when: 'CONFIG_TZ_PPC', if_true: files('tz-ppc.c'))
system_ss.add(when: 'CONFIG_IOTKIT_SECCTL', if_true: files('iotkit-secctl.c'))
system_ss.add(when: 'CONFIG_IOTKIT_SYSCTL', if_true: files('iotkit-sysctl.c'))
system_ss.add(when: 'CONFIG_IOTKIT_SYSINFO', if_true: files('iotkit-sysinfo.c'))
system_ss.add(when: 'CONFIG_ARMSSE_CPU_PWRCTRL', if_true: files('armsse-cpu-pwrctrl.c'))
system_ss.add(when: 'CONFIG_ARMSSE_CPUID', if_true: files('armsse-cpuid.c'))
system_ss.add(when: 'CONFIG_ARMSSE_MHU', if_true: files('armsse-mhu.c'))

system_ss.add(when: 'CONFIG_PVPANIC_ISA', if_true: files('pvpanic-isa.c'))
system_ss.add(when: 'CONFIG_PVPANIC_PCI', if_true: files('pvpanic-pci.c'))
system_ss.add(when: 'CONFIG_PVPANIC_MMIO', if_true: files('pvpanic-mmio.c'))
system_ss.add(when: 'CONFIG_AUX', if_true: files('auxbus.c'))
system_ss.add(when: 'CONFIG_ASPEED_SOC', if_true: files(
  'aspeed_acry.c',
  'aspeed_hace.c',
  'aspeed_lpc.c',
  'aspeed_ltpi.c',
  'aspeed_pwm.c',
  'aspeed_scu.c',
  'aspeed_sbc.c',
  'aspeed_sdmc.c',
  'aspeed_xdma.c',
  'aspeed_peci.c',
  'aspeed_sli.c'))

system_ss.add(when: 'CONFIG_MSF2', if_true: files('msf2-sysreg.c'))
system_ss.add(when: 'CONFIG_NRF51_SOC', if_true: files('nrf51_rng.c'))

system_ss.add(when: 'CONFIG_GRLIB', if_true: files('grlib_ahb_apb_pnp.c'))

system_ss.add(when: 'CONFIG_I2C_ECHO', if_true: files('i2c-echo.c'))

system_ss.add(when: 'CONFIG_AVR_POWER', if_true: files('avr_power.c'))

system_ss.add(when: 'CONFIG_MAC_VIA', if_true: files('mac_via.c'))

specific_ss.add(when: 'CONFIG_MIPS_CPS', if_true: files('mips_cmgcr.c', 'mips_cpc.c'))
specific_ss.add(when: 'CONFIG_MIPS_ITU', if_true: files('mips_itu.c'))

specific_ss.add(when: 'CONFIG_RISCV_MIPS_CMGCR', if_true: files('riscv_cmgcr.c'))
specific_ss.add(when: 'CONFIG_RISCV_MIPS_CPC', if_true: files('riscv_cpc.c'))
if igvm.found()
   system_ss.add(when: 'CONFIG_FW_CFG_DMA', if_true: files('vmlaunchupdate.c'))
endif

system_ss.add(when: 'CONFIG_SBSA_REF', if_true: files('sbsa_ec.c'))

# HPPA devices
system_ss.add(when: 'CONFIG_LASI', if_true: files('lasi.c'))

system_ss.add(when: 'CONFIG_AXIADO_CLK', if_true: files('axiado_clk.c'))

# Qualcomm Hexagon DSP subsystems
system_ss.add(when: 'CONFIG_QCOM_QDSP6SS_CLK', if_true: files('qcom-qdsp6ss-clk.c'))

system_ss.add(when: 'CONFIG_SGI_L1_IDENTITY', if_true: files('sgi-l1-identity.c'))
system_ss.add(when: 'CONFIG_SGI_L1_SIGNAL_LINK',
              if_true: files('sgi-l1-signal-link.c'))
system_ss.add(when: 'CONFIG_SGI_L1',
              if_true: files('sgi-l1.c', 'sgi-l1-env.c', 'sgi-l1-pbay.c',
                             'sgi-l1-link.c', 'sgi-l1-frame.c',
                             'sgi-l1-sn2.c'))
system_ss.add(when: 'CONFIG_SGI_PBAY', if_true: files('sgi-pbay.c'))
system_ss.add(when: 'CONFIG_SGI_BEDROCK_NI',
              if_true: files('sgi-bedrock-ni.c', 'sgi-bedrock-ni-regs.c'))
system_ss.add(when: 'CONFIG_SGI_BEDROCK_MD', if_true: files('sgi-bedrock-md.c'))
system_ss.add(when: 'CONFIG_SGI_BEDROCK_IO', if_true: files('sgi-bedrock-io.c'))
system_ss.add(when: 'CONFIG_SGI_BEDROCK_LB',
              if_true: files('sgi-bedrock-lb.c'))
system_ss.add(when: 'CONFIG_SGI_BEDROCK_XB',
              if_true: files('sgi-bedrock-xb.c'))
system_ss.add(when: 'CONFIG_SGI_BEDROCK_FLASH',
              if_true: files('sgi-bedrock-flash.c'))
system_ss.add(when: 'CONFIG_SGI_BEDROCK',
              if_true: files('sgi-bedrock.c', 'sgi-bedrock-pi.c'))

system_ss.add(when: 'CONFIG_SGI_COMMAND_PORT', if_true: files('sgi-command-port.c'))
system_ss.add(when: 'CONFIG_SGI_KONA_PORTS', if_true: files('sgi-kona-ports.c'))
system_ss.add(when: 'CONFIG_SGI_DEVICES', if_true: files('sgi-heart.c'))

# Qtest-only SGI devices. Each model they exercise is selected by
# CONFIG_SGI_TEST_FIXTURES, and each file is also gated on the machine
# or bus it only makes sense with.
system_ss.add(when: ['CONFIG_SGI_TEST_FIXTURES', 'CONFIG_PCI'],
              if_true: files('../../tests/qtest/fixtures/sgi-bridge-dma-test.c'))
system_ss.add(when: ['CONFIG_ALTIX350_TEST_FIXTURES', 'CONFIG_PCI'],
              if_true: files('../../tests/qtest/fixtures/sgi-bridge-dma-test.c'))
system_ss.add(when: ['CONFIG_SGI_TEST_FIXTURES', 'CONFIG_SGI_ODYSSEY'],
              if_true: files('../../tests/qtest/fixtures/sgi-dma-word-test.c'))
system_ss.add(when: ['CONFIG_SGI_TEST_FIXTURES', 'CONFIG_SGI_PI_GFX'],
              if_true: files('../../tests/qtest/fixtures/sgi-pi-gfx-test-head.c'))
system_ss.add(when: ['CONFIG_SGI_TEST_FIXTURES', 'CONFIG_SGI_SN0'],
              if_true: files('../../tests/qtest/fixtures/sgi-hub-test.c',
                             '../../tests/qtest/fixtures/sgi-router-test.c',
                             '../../tests/qtest/fixtures/sgi-xbow-transport-test.c'))
system_ss.add(when: 'CONFIG_SGI_TEST_FIXTURES',
              if_true: files('../../tests/qtest/fixtures/qtest-irq.c',
                             '../../tests/qtest/fixtures/sgi-command-port-test.c',
                             '../../tests/qtest/fixtures/sgi-heart-xtalk-test.c',
                             '../../tests/qtest/fixtures/sgi-iommu-notifier-test.c',
                             '../../tests/qtest/fixtures/sgi-xio-test-target.c'))

system_ss.add(when: 'CONFIG_MEMORY_TRANSACTION_TEST',
              if_true: files('memory-transaction-test.c'))

system_ss.add(when: 'CONFIG_SGI_BIC_BOARD_INTERFACE_C',
              if_true: files('sgi-bic-board-interface.c'))
system_ss.add(when: ['CONFIG_SGI_BIC_BOARD_INTERFACE', 'CONFIG_SGI_TEST_FIXTURES'],
              if_true: files('../../tests/qtest/bic-board-interface-fixture.c'))

system_ss.add(when: ['CONFIG_SGI_L1', 'CONFIG_SGI_TEST_FIXTURES'],
              if_true: files('../../tests/qtest/l1-query-routing-fixture.c'))

system_ss.add(when: ['CONFIG_SGI_TEST_FIXTURES', 'CONFIG_SGI_SN1'],
              if_true: files('../../tests/qtest/sgi-pci-expansion-ni-fixture.c'))

system_ss.add(when: ['CONFIG_SGI_L1', 'CONFIG_SGI_BIC_BOARD_INTERFACE',
                     'CONFIG_SGI_TEST_FIXTURES'],
              if_true: files('../../tests/qtest/l1-bic-startup-fixture.c'))

system_ss.add(when: ['CONFIG_SGI_KONA', 'CONFIG_SGI_TEST_FIXTURES'],
              if_true: files('../../tests/qtest/kona-read-fixture.c'))

system_ss.add(when: 'CONFIG_TSB12LV22', if_true: files('tsb12lv22.c'))

system_ss.add(when: 'CONFIG_SGI_VICE',
              if_true: files('sgi-vice.c', 'sgi-vice-msp.c'))
system_ss.add(when: 'CONFIG_SGI_GPU_TEST', if_true: files('sgi-gpu-test.c'))
