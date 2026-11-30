mips_system_ss.add(files(
  'cp0_helper.c',
  'debug.c',
  'r10k_helper.c',
  'r3k_helper.c',
  'r4000_sc.c',
  'special_helper.c',
  'tlb_helper.c',
))
mips_system_ss.add(when: sgi_gpu_dep,
  if_true: files('idle-detect.c'),
  if_false: files('idle-detect-stub.c'))
mips_system_ss.add(when: ['CONFIG_SEMIHOSTING'],
  if_true: files('mips-semi.c'),
  if_false: files('semihosting-stub.c')
)
mips_system_ss.add(when: 'TARGET_MIPS64', if_true: files(
  'lcsr_helper.c',
))
