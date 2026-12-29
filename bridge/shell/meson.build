# apklayer-shell needs Wayland; it is skipped where Wayland isn't available (e.g. macOS).
wl_client_dep = dependency('wayland-client', required: host_machine.system() == 'linux')
wl_protos_dep = dependency('wayland-protocols', required: host_machine.system() == 'linux')
cairo_dep = dependency('cairo', required: host_machine.system() == 'linux')
xkb_dep = dependency('xkbcommon', required: host_machine.system() == 'linux')
wl_cursor_dep = dependency('wayland-cursor', required: host_machine.system() == 'linux')
scanner = find_program('wayland-scanner', required: host_machine.system() == 'linux')
gio_shell_dep = dependency('gio-2.0', required: host_machine.system() == 'linux')  # Maliit's D-Bus: the on-screen keyboard of Lipstick and Lomiri (maliit.c)
if wl_client_dep.found() and wl_protos_dep.found() and xkb_dep.found() and cairo_dep.found() and scanner.found() and gio_shell_dep.found()
  protodir = wl_protos_dep.get_variable(pkgconfig: 'pkgdatadir')
  # name -> protocol xml (xdg-shell, cursor-shape for resize cursors and its tablet-v2 dependency)
  protocols = {
    'xdg-shell': protodir / 'stable/xdg-shell/xdg-shell.xml',
    'cursor-shape-v1': protodir / 'staging/cursor-shape/cursor-shape-v1.xml',
    'primary-selection-unstable-v1': protodir / 'unstable/primary-selection/primary-selection-unstable-v1.xml',  # primary.c
    'text-input-v3': protodir / 'unstable/text-input/text-input-unstable-v3.xml',
    'tablet-v2': protodir / 'unstable/tablet/tablet-unstable-v2.xml',
    'pointer-constraints-v1': protodir / 'unstable/pointer-constraints/pointer-constraints-unstable-v1.xml',  # mouse capture (pointerlock.c)
    'relative-pointer-v1': protodir / 'unstable/relative-pointer/relative-pointer-unstable-v1.xml',
    'linux-dmabuf-v1': protodir / 'stable/linux-dmabuf/linux-dmabuf-v1.xml',
    'viewporter': protodir / 'stable/viewporter/viewporter.xml',  # buffers of any scale shown at the window's logical size
    'fractional-scale-v1': protodir / 'staging/fractional-scale/fractional-scale-v1.xml',  # the compositor's preferred (fractional) scale per surface
    'xdg-activation-v1': protodir / 'staging/xdg-activation/xdg-activation-v1.xml',  # raising a window (activation.c)
    'xdg-decoration-unstable-v1': protodir / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',  # server-side title bars (decoration.c)
    'wayland-android': 'protocols/wayland-android.xml',  # libhybris's android_wlegl: gralloc buffers on Halium compositors (wlegl.c)
    'surface-extension': 'protocols/surface-extension.xml',  # Qt's qt_surface_extension: Lipstick's raise and lower (wlshell.c)
  }
  generated = []
  foreach name, xml : protocols
    generated += custom_target(name + '-client-header',
      output: name + '-client-protocol.h',
      input: xml,
      command: [scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
    generated += custom_target(name + '-code',
      output: name + '-protocol.c',
      input: xml,
      command: [scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
  endforeach
  # the render filter (sharpen.c): EGL, GBM and GLES; without them the shell builds without it
  egl_dep = dependency('egl', required: false)
  gbm_dep = dependency('gbm', required: false)
  gles_dep = dependency('glesv2', required: false)
  sharpen_src = []
  sharpen_deps = []
  sharpen_args = []
  if egl_dep.found() and gbm_dep.found() and gles_dep.found()
    sharpen_src = ['sharpen.c', 'sharpen_fg.c', 'sharpen_smaa.c', 'sharpen_cmaa.c', 'sharpen_temporal.c', 'sharpen_nn.c', 'sharpen_flow.c', 'sharpen_feather.c', 'sharpen_obj.c', 'sharpen_gputime.c', 'sharpen_still.c', 'sharpen_ahead.c', 'sharpen_stand.c', 'sharpen_reset.c']
    sharpen_deps = [egl_dep, gbm_dep, gles_dep]
    sharpen_args = ['-DHAVE_SHARPEN']
  endif
  # frame generation by ZeroFG needs the Vulkan headers (libvulkan itself is loaded at run time), from the system or the prebuilts
  vk_inc = []
  vk_dep = dependency('vulkan', required: false)
  if vk_dep.found()
    vk_inc = [vk_dep.partial_dependency(includes: true, compile_args: true)]
  elif prebuilts != '' and fs.exists(prebuilts / 'common/gfxstream/third_party/vulkan/include/vulkan/vulkan.h')
    vk_inc = [declare_dependency(include_directories: include_directories(prebuilts / 'common/gfxstream/third_party/vulkan/include', is_system: true))]
  endif
  if sharpen_src.length() > 0 and vk_inc.length() > 0
    sharpen_deps += vk_inc + [meson.get_compiler('c').find_library('dl', required: false)]
    # frame generation by ZeroFG (sharpen_zfg.cc; the engine vendored in zerofg/, Apache-2.0, its shaders prebuilt as SPIR-V headers)
    sharpen_src += ['sharpen_zfg.cc', 'zerofg/src/zerofg.cc', 'zerofg/src/df/df_context.cc', 'zerofg/src/rc7/rc7_context.cc', 'zerofg/src/hud/hud_layer.cc']
    sharpen_deps += [declare_dependency(include_directories: include_directories('zerofg/include', 'zerofg/src', 'zerofg/shaders/prebuilt/rc3'))]
    sharpen_args += ['-DHAVE_SHARPEN_ZFG']
  endif
  if sharpen_src.length() > 0  # the pass alone, for tests/vm/sharpen.py (not installed)
    sharpen_test = executable('sharpen-test', ['../../tests/hals/sharpen-test.c', sharpen_src], dependencies: sharpen_deps + [dependency('threads'), meson.get_compiler('c').find_library('m')], c_args: sharpen_args, override_options: ['cpp_std=c++20'])
    sharpen_win_test = executable('sharpen-win-test', ['../../tests/native/sharpen-win.c', generated], objects: sharpen_test.extract_objects(sharpen_src), include_directories: include_directories('.'),
        dependencies: sharpen_deps + [cairo_dep, wl_client_dep, xkb_dep, dependency('threads'), meson.get_compiler('c').find_library('m')], c_args: sharpen_args, link_language: 'cpp')
    test('sharpen-win', sharpen_win_test, suite: 'shell', timeout: 30)  # the filter's window side over a fake Wayland: a resize never shows a slot's old wl_buffer
    foreach n : ['reset', 'reset-neural', 'reset-silent']
      test('sharpen-win-' + n, sharpen_win_test, args: [n], suite: 'shell', timeout: 30)  # injected GPU resets: every frame shown, the filter made anew
    endforeach
    framegen_life = executable('framegen-life-test', ['../../tests/native/framegen-life.c', vk_inc.length() > 0 ? '../../tests/native/vk-fault.c' : [], 'dmabuf.c', 'sharpen_win.c', 'framegen.c', 'framegen_clock.c', generated], objects: sharpen_test.extract_objects(sharpen_src),
        include_directories: include_directories('.'), dependencies: sharpen_deps + [cairo_dep, wl_client_dep, xkb_dep, dependency('threads'), meson.get_compiler('c').find_library('m')], c_args: sharpen_args, link_language: 'cpp',
        link_args: vk_inc.length() > 0 ? ['-Wl,--wrap=dlsym', '-Wl,--wrap=eglGetProcAddress', '-Wl,--wrap=glFinish'] : [])
    foreach n, args : {'filter': ['LIFE_FILTER=1', 'LIFE_RESIZE=20'], 'native': ['LIFE_FILTER=0'], 'resize': ['LIFE_FILTER=0', 'LIFE_RESIZE=20'], 'close': ['LIFE_FILTER=0', 'LIFE_CLOSE=400'], 'reset': ['LIFE_FILTER=1', 'APKLAYER_GPU_RESET_TEST=300,2']}
      test('framegen-life-' + n, framegen_life, args: args, suite: 'shell', timeout: 60, is_parallel: false)  # frame generation over a fake compositor: every app buffer goes back once, nothing is left after the windows
    endforeach
    # the pass takes 1.2 s longer: another process filters until then (sharpen_stand.c), also when it dies, hangs, or its window is resized or closed
    foreach n, args : {'': ['LIFE_STAND=60'], '-resize': ['LIFE_STAND=30', 'LIFE_RESIZE=20'], '-close': ['LIFE_CLOSE=900'], '-die': ['LIFE_STAND=10', 'APKLAYER_FILTER_STANDIN_FAIL=die@10'],
                       '-hang': ['LIFE_STAND=10', 'LIFE_STARVED=4', 'APKLAYER_FILTER_STANDIN=1,0,2500', 'LIFE_SECS=8', 'APKLAYER_FILTER_STANDIN_FAIL=hang@10'], '-late': ['APKLAYER_FILTER_STANDIN_FAIL=hang@1']}
      test('framegen-life-standin' + n, framegen_life, args: ['LIFE_FILTER=1', 'LIFE_SLOW=900', 'LIFE_SECS=5', 'APKLAYER_FILTER_STANDIN=1,0,1200'] + args, suite: 'shell', timeout: 60, is_parallel: false)
    endforeach
    if vk_inc.length() > 0  # injected Vulkan failures under ZeroFG (vk-fault.c): the app's frames go on, ZeroFG comes back, nothing is left
      foreach n, f : {'lost': 'lost@100', 'submit': 'submit@100', 'stall': 'hang@100,2000', 'import': 'import@8,3', 'alloc': 'alloc@5,3', 'device': 'device@1', 'fencefd': 'fencefd@100,20'}
        test('framegen-life-vk-' + n, framegen_life, args: ['LIFE_FILTER=0', 'LIFE_ROUNDS=1', 'LIFE_SECS=8', 'LIFE_SLOW=1500', 'LIFE_STARVED=4', 'LIFE_VK_BACK=1', 'APKLAYER_FRAMEGEN_ZFG_RETRY=0.5', 'LIFE_VK=' + f],
            suite: 'shell', timeout: 60, is_parallel: false)
      endforeach
      test('framegen-life-vk-hang', framegen_life, args: ['LIFE_FILTER=0', 'LIFE_ROUNDS=1', 'LIFE_SECS=16', 'LIFE_SLOW=1500', 'LIFE_STARVED=4', 'LIFE_VK_BACK=2', 'APKLAYER_FRAMEGEN_ZFG_RETRY=0.5', 'LIFE_VK=hang@100,7000'],
          suite: 'shell', timeout: 60, is_parallel: false)  # past the first retry: ZeroFG gets a new device (5 s was a race on AMD)
      test('framegen-life-vk-resize', framegen_life, args: ['LIFE_FILTER=0', 'LIFE_ROUNDS=1', 'LIFE_SECS=8', 'LIFE_SLOW=1500', 'LIFE_STARVED=4', 'LIFE_RESIZE=20', 'APKLAYER_FRAMEGEN_ZFG_RETRY=0.5', 'LIFE_VK=hang@100,4000'],
          suite: 'shell', timeout: 60, is_parallel: false)  # its buffers go while its work hangs: the main loop does not wait for that
      test('framegen-life-vk-close', framegen_life, args: ['LIFE_FILTER=0', 'LIFE_ROUNDS=1', 'LIFE_SECS=8', 'LIFE_SLOW=1500', 'LIFE_STARVED=4', 'LIFE_CLOSE=1200', 'APKLAYER_FRAMEGEN_ZFG_RETRY=0.5', 'LIFE_VK=hang@100,3000'],
          suite: 'shell', timeout: 60, is_parallel: false)  # windows closed while ZeroFG's work hangs
    endif
  endif
  test('window-mode', executable('window-mode-test', ['../../tests/native/window-mode.c', generated], include_directories: include_directories('.'),
      dependencies: [cairo_dep, gio_shell_dep, wl_client_dep, wl_cursor_dep, xkb_dep, meson.get_compiler('c').find_library('m')], pie: false, link_args: ['-no-pie', '-Wl,--unresolved-symbols=ignore-all']),  # in a PIE ld makes R_*_NONE PLT relocations of them, which ld.so refuses
    suite: 'shell', timeout: 30)  # WM_AUTO by session and panel (issue #8), meson test -C b --suite shell
  executable('apklayer-shell',
    ['main.c', 'client.c', 'window.c', 'taskwindow.c', 'geometry.c', 'pointer.c', 'pointerlock.c', 'keyboard.c', 'registry.c', 'clipboard.c', 'clipboard_rich.c', 'primary.c', 'dragicon.c', 'lomiri_clip.c', 'textinput.c', 'touch.c', 'decor.c', 'decor_draw.c', 'navbar.c', 'mobile.c', 'appinfo.c', 'dmabuf.c', 'dmabuf_shm.c', 'feedback.c', 'splash.c', 'vsync.c', 'testinput.c', 'activation.c', 'decoration.c', 'wlegl.c', 'wlshell.c', 'maliit.c', 'tablet.c', 'gamepad.c', 'keymap.c', 'keymap_edit.c', 'keymap_overlay.c', 'perf.c', 'sharpen_win.c', 'framegen.c', 'framegen_clock.c', sharpen_src, generated],
    dependencies: [dependency('threads'), cairo_dep, gio_shell_dep, wl_client_dep, wl_cursor_dep, xkb_dep, sharpen_deps, meson.get_compiler('c').find_library('m')],  # hypot (splash.c): glibc 2.39 (Ubuntu 24.04) does not pull libm in by itself
    c_args: ['-Werror=incompatible-pointer-types', '-Werror=implicit-function-declaration', sharpen_args],
    override_options: ['cpp_std=c++20'],
    install: true, install_dir: pkg_lib / 'bridge/shell')
endif
