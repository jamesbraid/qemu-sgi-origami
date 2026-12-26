
testblock = declare_dependency(dependencies: [block], sources: 'iothread.c')

# Unit tests selected by the SGI Meson suite, listed by test name.
fork_unit_tests = [
  'test-net-crc', 'test-i960', 'test-ia64-decode', 'test-ia64-alat-log',
  'test-mips-cp0-cause', 'test-sgi-l1-frame', 'test-sgi-sn2-l1',
  'test-onewire', 'test-i2c-masters', 'test-i2c-wire', 'test-crime-texture',
  'test-sgi-o2000-module-mgmt', 'test-sgi-o2000-module-mgmt-real',
  'test-sgi-router', 'test-sn0-fabric-routed', 'test-sgi-net-port',
  'test-sn1-topology',
  'test-sn-builder', 'test-sn-model', 'test-sgi-prom-image',
  'test-sgi-initial-flash',
  'test-sgi-machine-init', 'test-sgi-synthetic-serial',
  'test-sgi-host-memory',
  'test-sgi-board-identity', 'test-sgi-board-mac', 'test-sgi-l1-settings',
  'test-sgi-bedrock-ni', 'test-sgi-pi-gfx', 'test-sgi-poll-sleep',
  'test-sgi-head-guard',
  'test-sgi-graphics-host',
  'test-sgi-rad1-audio-pcm',
  'test-sgi-x-gc',
  'test-sgi-memory', 'test-sgi-dma', 'test-sgi-scanout', 'test-sgi-gl',
  'test-sgi-gl-vmstate',
  'test-sgi-renderer', 'test-sgi-renderer-gl',
  'test-sgi-render-resource', 'test-sgi-egl-display', 'test-sgi-video-port',
  'test-sgi-vice-msp',
  'test-sgi-gbe-scan', 'test-sgi-o2-regs', 'test-crime-texture-differential',
  'test-crime-engine-differential', 'test-crime-mte-replay',
  'test-crime-render-replay', 'test-crime-gl-transfer-differential',
  'test-crime-plan-differential', 'test-crime-tiled-differential',
  'test-crime-2d-differential',
  'test-sgi-video-source',
  'test-display-shm-handle',
]

tests = {
  'check-block-qdict': [],
  'check-qdict': [],
  'check-qnum': [],
  'check-qstring': [],
  'check-qlist': [],
  'check-qnull': [],
  'check-qobject': [],
  'check-qjson': [],
  'check-json-parser': [],
  'check-qlit': [],
  'test-error-report': [],
  'test-qobject-output-visitor': [testqapi],
  'test-clone-visitor': [testqapi],
  'test-qobject-input-visitor': [testqapi],
  'test-forward-visitor': [testqapi],
  'test-string-input-visitor': [testqapi],
  'test-string-output-visitor': [testqapi],
  'test-visitor-serialization': [testqapi],
  'test-bitmap': [],
  'test-resv-mem': [],
  # all code tested by test-x86-topo is inside topology.h
  'test-x86-topo': [],
  'test-cutils': [],
  'test-div128': [],
  'test-shift128': [],
  'test-mul64': [],
  # all code tested by test-int128 is inside int128.h
  'test-int128': [],
  'test-sgi-l1-frame': ['../../hw/misc/sgi-l1-frame.c'],
  'test-sgi-sn2-l1': ['../../hw/misc/sgi-l1-sn2.c',
                       '../../hw/misc/sgi-l1-frame.c',
                       '../../hw/core/qdev-properties-system.c',
                       qom, hwcore, migration, io, chardev, block],
  'test-i960': ['../../hw/coproc/i960/i960.c', migration, io],
  'test-ia64-decode': ['../../target/ia64/decoder.c',
                       '../../target/ia64/decode/decode.c'],
  'test-ia64-alat-log': ['../../target/ia64/arch/alat-log.c'],
  'test-mips-cp0-cause': [],
  'rcutorture': [],
  'test-rcu-list': [],
  'test-rcu-simpleq': [],
  'test-rcu-tailq': [],
  'test-rcu-slist': [],
  'test-qdist': [],
  'test-qht': [],
  'test-qtree': [],
  'test-bitops': [],
  'test-net-crc': ['../../net/crc.c'],
  'test-bitcnt': [],
  'test-qgraph': ['../qtest/libqos/qgraph.c'],
  'check-qom-interface': [qom],
  'check-qom-proplist': [qom],
  'test-qemu-opts': [],
  'test-keyval': [testqapi],
  'test-onewire': ['../../hw/1wire/crc.c', '../../hw/1wire/core.c',
                   '../../hw/1wire/ds2502.c', '../../hw/1wire/ds2505.c',
                   qom, hwcore, migration],
  'test-i2c-masters': ['../../hw/i2c/core.c', '../../hw/i2c/i2c-wire.c',
                       qom, hwcore, migration, io],
  'test-i2c-wire': ['../../hw/i2c/core.c', '../../hw/i2c/i2c-wire.c',
                    qom, hwcore, migration, io],
  'test-sgi-o2000-module-mgmt': ['../../hw/core/reset.c',
                                 '../../hw/core/qdev-properties-system.c',
                                 '../../hw/core/sysbus.c',
                                 '../../hw/core/qdev-fw.c',
                                 '../../hw/core/fw-path-provider.c',
                                 '../../hw/1wire/crc.c',
                                 '../../hw/1wire/core.c',
                                 '../../hw/1wire/ds2502.c',
                                 '../../hw/1wire/ds2505.c',
                                 '../../hw/misc/sgi-board-record.c',
                                 '../../hw/i2c/core.c',
                                 '../../hw/i2c/i2c-wire.c',
                                 '../../hw/i2c/pcf8584.c',
                                 '../../hw/gpio/pcf8574.c',
                                 '../../hw/misc/sgi-elsc.c',
                                 '../../hw/misc/sgi-sn0-module-management.c',
                                 '../../hw/nvram/sgi-elsc-nvram.c',
                                 '../../hw/nvram/sgi-elsc-nvram-image.c',
                                 'test-sgi-o2000-module-mgmt-stubs.c',
                                 qom, hwcore, migration, io, chardev, block],
  'test-sgi-o2000-module-mgmt-real': ['../../hw/core/reset.c',
                                 '../../hw/core/qdev-properties-system.c',
                                 '../../hw/core/sysbus.c',
                                 '../../hw/core/qdev-fw.c',
                                 '../../hw/core/fw-path-provider.c',
                                 '../../hw/1wire/crc.c',
                                 '../../hw/1wire/core.c',
                                 '../../hw/1wire/ds2502.c',
                                 '../../hw/1wire/ds2505.c',
                                 '../../hw/misc/sgi-board-record.c',
                                 '../../hw/i2c/core.c',
                                 '../../hw/i2c/i2c-wire.c',
                                 '../../hw/i2c/pcf8584.c',
                                 '../../hw/gpio/pcf8574.c',
                                 '../../hw/misc/sgi-elsc.c',
                                 '../../hw/misc/sgi-sn0-module-management.c',
                                 '../../hw/nvram/sgi-elsc-nvram.c',
                                 '../../hw/nvram/sgi-elsc-nvram-image.c',
                                 'test-sgi-o2000-module-mgmt-stubs.c',
                                 qom, hwcore, migration, io, chardev, block],
  'test-sgi-router': ['../../hw/misc/sgi-router.c',
                      '../../hw/misc/sgi-board-record.c',
                      '../../hw/mips/sgi/net-port.c',
                      '../../hw/mips/sgi/net-cable.c',
                      '../../hw/core/reset.c',
                      '../../hw/1wire/core.c', '../../hw/1wire/crc.c',
                      '../../hw/1wire/ds2505.c',
                      qom, hwcore, migration, io],
  'test-sn0-fabric-routed': ['../../hw/misc/sgi-router.c',
                            '../../hw/misc/sgi-board-record.c',
                            '../../hw/mips/sgi/net-port.c',
                            '../../hw/mips/sgi/net-cable.c',
                            '../../hw/core/reset.c', '../../hw/1wire/core.c',
                            '../../hw/1wire/crc.c', '../../hw/1wire/ds2505.c',
                            qom, hwcore, migration, io],
  'test-sgi-net-port': ['../../hw/mips/sgi/net-port.c',
                        '../../hw/mips/sgi/net-cable.c',
                        qom, hwcore, migration, io],
  'test-sn1-topology': ['../../hw/mips/sgi/sn1-topology.c'],
  'test-sn-builder': ['../../hw/mips/sgi/sn-model-runtime.c'],
  'test-sgi-prom-image': ['../../hw/mips/sgi/prom-image.c', zlib],
  'test-sgi-initial-flash': ['../../hw/mips/sgi/initial-flash.c'],
  # all code tested by test-sgi-synthetic-serial is inside its header
  'test-sgi-synthetic-serial': [],
  # all code tested by test-sgi-board-identity is inside its header
  'test-sgi-board-identity': [],
  'test-sgi-board-mac': ['../../hw/mips/sgi/board-mac.c', qom, hwcore],
  # all code tested by test-sgi-o2-regs is inside the generated headers
  'test-sgi-o2-regs': [],
  'test-sgi-l1-settings': ['../../hw/nvram/sgi-l1-settings-image.c'],
  # all code tested by test-sgi-rad1-audio-pcm is inside sgi-rad1-audio-pcm.h
  'test-sgi-rad1-audio-pcm': [],
  'test-logging': [],
  'test-qapi-util': [],
  'test-interval-tree': [],
  'test-fifo': [],
  'test-envlist': [],
}

if have_system or have_tools
  tests += {
    'test-qmp-event': [testqapi],
  }

  if seccomp.found()
    tests += {'test-seccomp': ['../../system/qemu-seccomp.c', seccomp]}
  endif
endif

if have_block
  tests += {
    'test-coroutine': [testblock],
    'test-aio': [testblock],
    'test-aio-multithread': [testblock],
    'test-throttle': [testblock],
    'test-thread-pool': [testblock],
    'test-hbitmap': [testblock],
    'test-bdrv-drain': [testblock],
    'test-bdrv-graph-mod': [testblock],
    'test-blockjob': [testblock],
    'test-blockjob-txn': [testblock],
    'test-block-backend': [testblock],
    'test-block-accounting': [testblock],
    'test-block-iothread': [testblock],
    'test-write-threshold': [testblock],
    'test-crypto-hash': [crypto],
    'test-crypto-hmac': [crypto],
    'test-crypto-cipher': [crypto],
    'test-crypto-akcipher': [crypto],
    'test-crypto-secret': [crypto, keyutils],
    'test-crypto-der': [crypto],
    'test-authz-simple': [authz],
    'test-authz-list': [authz],
    'test-authz-listfile': [authz],
    'test-io-task': [testblock],
    'test-io-channel-socket': ['socket-helpers.c', 'io-channel-helpers.c', io],
    'test-io-channel-file': ['io-channel-helpers.c', io],
    'test-io-channel-command': ['io-channel-helpers.c', io],
    'test-io-channel-buffer': ['io-channel-helpers.c', io],
    'test-io-channel-null': [io],
    'test-crypto-ivgen': [io],
    'test-crypto-afsplit': [io],
    'test-crypto-block': [io],
    'test-timed-average': [],
    'test-uuid': [],
  }
  if gnutls.found() and \
     tasn1.found() and \
     host_os != 'windows'
    tests += {
      'test-crypto-tlscredsx509': ['crypto-tls-x509-helpers.c',
                                   tasn1, crypto, gnutls],
      'test-crypto-tlssession': ['crypto-tls-x509-helpers.c', 'crypto-tls-psk-helpers.c',
                                 tasn1, crypto, gnutls],
      'test-io-channel-tls': ['io-channel-helpers.c', 'crypto-tls-x509-helpers.c',
                              tasn1, io, crypto, gnutls]}
  endif
  if pam.found()
    tests += {'test-authz-pam': [authz]}
  endif
  if host_os != 'windows'
    tests += {
      'test-io-channel-websock': [io],
      'test-image-locking': [testblock],
      'test-nested-aio-poll': [],
    }
  endif
  if config_host_data.get('CONFIG_REPLICATION')
    tests += {'test-replication': [testblock]}
  endif
  tests += {'test-crypto-pbkdf': [io]}
endif

if have_system and opengl.found()
  renderer_gl_test = ['../../hw/display/sgi/renderer-gl.c',
                      '../../hw/display/sgi/renderer.c',
                      '../../hw/display/sgi/render-shadow.c',
                      '../../hw/display/sgi/render-resource.c',
                      '../../hw/display/sgi/gl-context.c',
                      '../../hw/display/sgi/rasterizer.c',
                      '../../hw/display/sgi/x-gc.c',
                      '../../hw/display/sgi/board-memory.c',
                      '../../ui/sgi-renderer.c', '../../ui/egl-helpers.c',
                      '../../ui/dmabuf.c', opengl, pixman, migration, io]
  if gbm.found()
    renderer_gl_test += ['../../util/drm.c', gbm]
    tests += {
      'test-sgi-egl-display': ['../../ui/egl-helpers.c', '../../ui/egl-context.c',
                               '../../ui/dmabuf.c',
                               opengl, gbm, pixman],
    }
  endif
  tests += {'test-sgi-renderer-gl': renderer_gl_test}
endif

if have_system
  tests += {
    'test-display-shm-handle': [pixman],
    'test-sgi-renderer': ['../../ui/sgi-renderer.c'],
    'ptimer-test': ['ptimer-test-stubs.c', meson.project_source_root() / 'hw/core/ptimer.c'],
    'test-sgi-bedrock-ni': ['../../hw/misc/sgi-bedrock-ni-regs.c'],
    'test-sgi-pi-gfx': ['../../hw/mips/sgi/pi-gfx.c'],
    'test-sgi-poll-sleep': ['../../hw/mips/sgi/sn-poll-sleep.c'],
    'test-dsp56300': ['../../hw/coproc/dsp56300/dsp56300.c',
                      '../../hw/coproc/dsp56300/dsp56300-alu.c',
                      '../../hw/coproc/dsp56300/dsp56300-ops.c',
                      migration, io],
    'test-sgi-head-guard': ['../../hw/display/sgi/head-guard.c'],
    'test-sgi-graphics-host': ['../../hw/mips/sgi/sgi-graphics-host.c'],
    'test-sgi-x-gc': ['../../hw/display/sgi/x-gc.c',
                      '../../hw/display/sgi/board-memory.c', migration, io],
    'test-sgi-memory': ['../../hw/display/sgi/board-memory.c',
                        migration, io],
    'test-sgi-gl': ['../../hw/display/sgi/gl-context.c',
                    '../../hw/display/sgi/x-gc.c',
                    '../../hw/display/sgi/rasterizer.c',
                    '../../hw/display/sgi/board-memory.c',
                    migration, io],
    'test-sgi-render-resource': ['../../hw/display/sgi/render-resource.c'],
    'test-sgi-gl-vmstate': ['../../hw/display/sgi/gl-context.c',
                            migration, io],
    'test-sgi-dma': ['../../hw/display/sgi/board-memory.c',
                     '../../hw/display/sgi/pixel-dma.c',
                     '../../hw/display/sgi/command-fetch.c',
                     migration, io],
    'test-sgi-vice-msp': ['../../hw/misc/sgi-vice-msp.c', migration, io],
    'test-sgi-video-port': ['../../hw/display/sgi/video-port.c'],
    'test-sgi-video-source': ['../../hw/display/sgi/video-source.c',
                              '../../hw/display/sgi/video-port.c'],
    'test-sgi-scanout': ['../../hw/display/sgi/scanout.c',
                         '../../hw/display/sgi/video-timing.c',
                         '../../hw/display/sgi/video-port.c',
                         'test-sgi-scanout-stubs.c',
                         '../../ui/display-shm-stub.c',
                         migration, io, pixman, opengl],
    'test-iov': [],
    'test-opts-visitor': [testqapi],
    'test-xs-node': [qom],
    'test-virtio-dmabuf': [meson.project_source_root() / 'hw/display/virtio-dmabuf.c'],
    'test-qmp-cmds': [testqapi],
    'test-xbzrle': [migration],
    'test-util-sockets': ['socket-helpers.c'],
    'test-base64': [],
    'test-bufferiszero': [],
    'test-smp-parse': [qom, meson.project_source_root() / 'hw/core/machine-smp.c'],
    'test-vmstate': [migration, io],
    'test-cpr': [migration, io, meson.project_source_root() / 'migration/cpr.c'],
    'test-yank': ['socket-helpers.c', qom, io, chardev],
    'test-ram-discard-manager': [
      'test-ram-discard-manager.c',
      'test-ram-discard-manager-stubs.c',
      meson.project_source_root() / 'system/ram-discard-manager.c',
      genh, qemuutil, qom
    ],
  }
  if config_host_data.get('CONFIG_INOTIFY1')
    tests += {'test-util-filemonitor': []}
  endif

  # Some tests: test-char, test-qdev-global-props, and test-qga,
  # are not runnable under TSan due to a known issue.
  # https://github.com/google/sanitizers/issues/1116
  if not get_option('tsan')
    if host_os != 'windows'
        tests += {
          'test-char': ['socket-helpers.c', 'wctablet-stubs.c',
                       '../../chardev/wctablet.c', qom, io, chardev]
        }
    endif

    tests += {
      'test-qdev-global-props': [qom, hwcore]
    }
  endif
  tests += {'test-qdev': [qom, hwcore]}
endif

if host_os != 'windows'
  tests += {'test-shm-alloc': []}
endif

# Bionic's <scsi/sg.h> reuses QEMU's SCSI status names with other values.
if host_os == 'linux'
  tests += {'test-scsi-status': ['test-scsi-status-sg.c']}
endif

if have_ga and host_os in ['freebsd', 'linux']
  tests += {'test-qga': ['../qtest/libqmp.c', '../qtest/libqtest.c']}
  test_deps += {'test-qga': qga}
endif

if have_rust and have_system
  tests += {
    'test-sgi-gbe-scan': ['gbe-scan-reference.c', sgi_crime_dep],
    'test-crime-texture': ['crime-texture-361-reference.c',
                           'crime-texture-82-reference.c', sgi_crime_dep],
    'test-crime-texture-differential': ['crime-texture-baseline.c',
                                        sgi_crime_dep],
    'test-crime-engine-differential': ['frozen_crime_engine.c',
                                       'crime-engine-host.c',
                                       'crime-engine-pair.c',
                                       '../../hw/mips/sgi/crime-engine.c',
                                       '../../fpu/softfloat.c',
                                       sgi_crime_dep],
    'test-crime-mte-replay': ['frozen_crime_engine.c', 'crime-engine-host.c',
                              'crime-engine-pair.c',
                              '../../hw/mips/sgi/crime-engine.c',
                              '../../fpu/softfloat.c', sgi_crime_dep],
    'test-crime-render-replay': ['frozen_crime_engine.c',
                                 'crime-engine-host.c', 'crime-engine-pair.c',
                                 '../../hw/mips/sgi/crime-engine.c',
                                 '../../fpu/softfloat.c', sgi_crime_dep],
    'test-crime-gl-transfer-differential': ['frozen_crime_engine.c',
                                            'crime-engine-host.c',
                                            'crime-engine-pair.c',
                                            '../../hw/mips/sgi/crime-engine.c',
                                            '../../fpu/softfloat.c',
                                            sgi_crime_dep],
    'test-crime-tiled-differential': ['frozen_crime_engine.c',
                                      'crime-engine-host.c',
                                      'crime-engine-pair.c',
                                      '../../hw/mips/sgi/crime-engine.c',
                                      '../../fpu/softfloat.c',
                                      sgi_crime_dep],
    'test-crime-plan-differential': ['frozen_crime_engine.c',
                                     'crime-engine-host.c',
                                     'crime-engine-pair.c',
                                     '../../hw/mips/sgi/crime-engine.c',
                                     '../../fpu/softfloat.c',
                                     sgi_crime_dep],
    'test-crime-2d-differential': ['frozen_crime_engine.c',
                                   'crime-engine-host.c',
                                   'crime-engine-pair.c',
                                   '../../hw/mips/sgi/crime-engine.c',
                                   '../../fpu/softfloat.c',
                                   sgi_crime_dep],
  }
endif

test_env = environment()
test_env.set('G_TEST_SRCDIR', meson.current_source_dir())
test_env.set('G_TEST_BUILDDIR', meson.current_build_dir())

if is_variable('sgi_machines_embed_c')
  tests += {'test-sn-model': ['../../hw/mips/sgi/sn-model-runtime.c',
                              '../../hw/mips/sgi/sgi-machines.c',
                              '../../hw/mips/sgi/sgi-compose.c',
                              '../../hw/mips/sgi/sgi-describe.c',
                              sgi_machines_embed_c]}
endif

# Runs the built tool rather than linking its sources.
if is_variable('qemu_sgi_machine_init')
  tests += {'test-sgi-machine-init': ['../../hw/rtc/m48t35-ip27.c']}
  test_deps += {'test-sgi-machine-init': qemu_sgi_machine_init}
  test_env.set('QEMU_SGI_MACHINE_INIT', qemu_sgi_machine_init.full_path())
endif

# Runs the built emulator against the AAudio device.
if aaudio.found() and emulators.has_key('qemu-system-mips64')
  tests += {'test-aaudio': []}
  test_deps += {'test-aaudio': emulators['qemu-system-mips64']}
  test_env.set('QEMU_AUDIO_TEST_BINARY',
               emulators['qemu-system-mips64'].full_path())
endif

# Longer timeouts that leave a test in its quick suites, unlike slow_tests.
unit_timeouts = {
  'test-sgi-renderer-gl': 240,
  # About 70 tool runs, each writing a 16 MiB flash per node; with
  # --skip-fsync, 17-35 s on a loaded host.
  'test-sgi-machine-init': 120,
  # The replays take 0.1 s (MTE) and 4 s (each render part) here, and about
  # twice that on a slow CI runner; the limit leaves room for a loaded one.
  'test-crime-mte-replay': 120,
  'test-crime-render-replay': 120,
  # 10 to 18 s on CI runners against the 30 s default.
  'test-crime-engine-differential': 120,
  'test-crime-tiled-differential': 120,
  'test-crime-2d-differential': 120,
}

# Replays split by the shim's CRIME_REPLAY_SHARD, so each part fits its timeout.
replay_shards = {'test-crime-render-replay': 2}

# Run again with a host that serves runs, which compares RAM and results only.
crime_runs_variants = [
  'test-crime-engine-differential', 'test-crime-mte-replay',
  'test-crime-render-replay', 'test-crime-gl-transfer-differential',
  'test-crime-plan-differential', 'test-crime-tiled-differential',
  'test-crime-2d-differential',
]

slow_tests = {
  'test-aio-multithread' : 120,
  'test-bufferiszero': 60,
  'test-crypto-block' : 300,
  'test-crypto-tlscredsx509': 90,
  'test-crypto-tlssession': 90,
  'test-replication': 60,
  'rcutorture': 30,
  'test-rcu-list': 30,
  'test-rcu-simpleq': 30,
  'test-rcu-tailq': 30,
  'test-rcu-slist': 30,
  'test-thread-pool': 30,
}

foreach test_name, extra: tests
  src = [test_name + '.c']
  deps = [qemuutil]
  if extra.length() > 0
    # use a sourceset to quickly separate sources and deps
    test_ss = ss.source_set()
    test_ss.add(extra)
    src += test_ss.all_sources()
    deps += test_ss.all_dependencies()
  endif
  test_link_args = []
  test_c_args = []
  if test_name in ['test-sgi-gl', 'test-sgi-gl-vmstate'] and meson.get_compiler('c').has_link_argument('-Wl,--wrap=g_try_realloc_n')
    test_link_args = ['-Wl,--wrap=g_try_realloc_n']
    test_c_args = ['-DSGI_GL_ALLOCATION_WRAP']
  endif
  # Same flag as hw/display/sgi/meson.build, so the digests match on arm64.
  if test_name in ['test-sgi-gl', 'test-sgi-gl-vmstate',
                   'test-sgi-renderer',
                   'test-sgi-renderer-gl', 'test-crime-engine-differential']
    test_c_args += ['-ffp-contract=off']
  endif
  if test_name in ['test-crime-texture', 'test-crime-texture-differential']
    test_c_args += ['-DCRIME_TEXTURE_TEST']
  endif
  if test_name in ['test-crime-texture', 'test-crime-texture-differential'] and meson.get_compiler('c').has_link_argument('-Wl,--wrap=g_try_malloc')
    test_link_args = ['-Wl,--wrap=g_try_malloc', '-Wl,--wrap=g_try_malloc0',
                      '-Wl,--wrap=g_try_malloc0_n']
    test_c_args += ['-DCRIME_TEXTURE_ALLOCATION_WRAP']
  endif
  if test_name == 'test-sgi-gl'
    test_c_args += ['-DSGI_GL_TEXTURE_TEST']
    if meson.get_compiler('c').has_link_argument('-Wl,--wrap=g_get_num_processors')
      test_link_args += ['-Wl,--wrap=g_get_num_processors']
      test_c_args += ['-DSGI_GL_PROCESSORS_WRAP']
    endif
  endif
  exe = executable(test_name, src, genh, dependencies: deps,
                   link_args: test_link_args, c_args: test_c_args)

  shards = replay_shards.get(test_name, 1)
  foreach shard : range(shards)
    shard_env = test_env
    shard_name = test_name
    if shards > 1
      shard_env = {'G_TEST_SRCDIR': meson.current_source_dir(),
                   'G_TEST_BUILDDIR': meson.current_build_dir(),
                   'CRIME_REPLAY_SHARD': '@0@/@1@'.format(shard, shards)}
      shard_name = '@0@-@1@of@2@'.format(test_name, shard + 1, shards)
    endif
    test(shard_name, exe,
         depends: test_deps.get(test_name, []),
         env: shard_env,
         args: ['--tap', '-k'],
         protocol: 'tap',
         timeout: slow_tests.get(test_name, unit_timeouts.get(test_name, 30)),
         priority: slow_tests.get(test_name, 30),
         suite: ['unit'] +
                (test_name in fork_unit_tests ? ['sgi', 'sgi-unit'] : []) +
                (slow_tests.has_key(test_name) ? ['slow'] : []))
    if test_name in crime_runs_variants
      runs_env = {'G_TEST_SRCDIR': meson.current_source_dir(),
                  'G_TEST_BUILDDIR': meson.current_build_dir(),
                  'CRIME_TEST_RUNS': '1'}
      if shards > 1
        runs_env += {'CRIME_REPLAY_SHARD': '@0@/@1@'.format(shard, shards)}
      endif
      test(shard_name + '-runs', exe,
           depends: test_deps.get(test_name, []),
           env: runs_env,
           args: ['--tap', '-k'],
           protocol: 'tap',
           timeout: slow_tests.get(test_name, unit_timeouts.get(test_name, 30)),
           priority: slow_tests.get(test_name, 30),
           suite: ['unit', 'sgi', 'sgi-unit'])
    endif
  endforeach
endforeach

# Multi targets test
if multi_target_objects != []
  test('test-multi-target',
       executable('test-multi-target',
                  sources: [multi_target_crates, files('test-multi-target.c')],
                  dependencies: multi_target_deps,
                  objects: multi_target_objects,
                  link_depends: [block_syms, qemu_syms],
                  link_args: multi_target_link_args),
       suite: ['unit'])
endif
