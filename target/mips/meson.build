mips_user_ss = ss.source_set()
mips_system_ss = ss.source_set()
mips_ss = ss.source_set()
mips_ss.add(files(
  'cpu.c',
  'fpu.c',
  'gdbstub.c',
  'msa.c',
  'r10k_cpu.c',
  'r3k_cpu.c',
  'r5000.c',
  'rm7000a.c',
))
mips_ss.add(zlib)

if have_system
  subdir('system')
endif

subdir('tcg')

target_arch += {'mips': mips_ss}
target_system_arch += {'mips': mips_system_ss}
target_user_arch += {'mips': mips_user_ss}
