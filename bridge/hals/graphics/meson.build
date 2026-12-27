# apklayer graphics HAL, host side (PLAN P7.1): GPU buffers from libgbm.
gbm_dep = dependency('gbm', required: false)
drm_dep = dependency('libdrm', required: false)
vulkan_dep = dependency('vulkan', required: false)
if gbm_dep.found() and drm_dep.found()
  gfx_inc = include_directories('include')
  # vkmodifiers.c needs only the Vulkan headers (the loader is dlopened); without them it keeps buffers LINEAR
  gfx_vk = []
  if vulkan_dep.found()
    gfx_vk = [vulkan_dep.partial_dependency(includes: true, compile_args: true)]
  elif prebuilts != '' and fs.exists(prebuilts / 'common/gfxstream/third_party/vulkan/include/vulkan/vulkan.h')  # as bridge/shell/meson.build
    gfx_vk = [declare_dependency(include_directories: include_directories(prebuilts / 'common/gfxstream/third_party/vulkan/include', is_system: true))]
  endif
  libgfx = shared_library('apklayer-hal-graphics', ['graphics.c', 'map.c', 'readback.c', 'blit.c', 'shadow.c', 'display.c', 'modifiers.c', 'vkmodifiers.c'],
    include_directories: gfx_inc, dependencies: [gbm_dep, drm_dep, dependency('threads'), dependency('dl')] + gfx_vk, install: true, install_dir: native_dir)
  executable('graphics-test', '../../../tests/hals/graphics-test.c',
    include_directories: gfx_inc, dependencies: [drm_dep], link_with: libgfx)
  executable('readback-test', '../../../tests/hals/readback-test.c',
    include_directories: gfx_inc, dependencies: [drm_dep, gbm_dep], link_with: libgfx)
  executable('display-test', '../../../tests/hals/display-test.c',
    include_directories: gfx_inc, dependencies: [drm_dep, dependency('threads')], link_with: libgfx)
  if meson.get_compiler('c').has_header('linux/sync_file.h')  # not in Sailfish's headers
    test('frame-pace', executable('frame-pace-test', '../../../tests/hals/frame-pace-test.c'), suite: 'hals', is_parallel: false)  # aosp/hals/graphics/FramePace.h: when a GPU-bound game's frames wait for each other
  endif
  test('display-resize', executable('display-resize-test', '../../../tests/hals/display-resize-test.c',
    include_directories: gfx_inc, link_with: libgfx))
  egl_dep = dependency('egl', required: false)
  glesv2_dep = dependency('glesv2', required: false)
  if egl_dep.found() and glesv2_dep.found()
    executable('egl-probe', '../../../tests/hals/egl-probe.c',
      include_directories: gfx_inc, dependencies: [drm_dep, gbm_dep, egl_dep, glesv2_dep], link_with: libgfx)
    scene_vk = []  # the tests' Vulkan game (tests/hals/gpu-scene-vk.h)
    scene_deps = [cc.find_library('m', required: false)]
    glslang = find_program('glslangValidator', required: false)
    if vulkan_dep.found() and glslang.found()
      scene_deps += declare_dependency(dependencies: vulkan_dep, compile_args: '-DHAVE_SCENE_VK')
      foreach s : ['vert', 'frag']
        scene_vk += custom_target('gpu-scene-vk-' + s, input: '../../../tests/hals/gpu-scene-vk.' + s, output: 'gpu-scene-vk.' + s + '.h',
          command: [glslang, '-V', '--target-env', 'vulkan1.3', '-x', '-o', '@OUTPUT@', '@INPUT@'])
      endforeach
    endif
    executable('framegen-client', ['../../../tests/hals/framegen-client.c', scene_vk],  # the app of tests/vm/framegen-window.py
      include_directories: gfx_inc, dependencies: [drm_dep, gbm_dep, egl_dep, glesv2_dep, dependency('threads'), scene_deps], link_with: libgfx)
    executable('gpu-load', ['../../../tests/hals/gpu-load.c', scene_vk], dependencies: [egl_dep, glesv2_dep, scene_deps])  # the load of tests/vm/framegen-load.py
    executable('gl-split-test', '../../../tests/hals/gl-split-test.c', dependencies: [gbm_dep, egl_dep, glesv2_dep])  # tests/vm/gl-split.py
    shared_module('kwin-nvidia', '../../../tests/native/kwin-nvidia.c',  # preloaded into the tests' own KWin (tests/lib/headless.py)
      dependencies: [drm_dep, gbm_dep, egl_dep, dependency('dl')])
    wls_dep = dependency('wayland-server', required: false)
    if wls_dep.found()
      shared_module('wlr-vblank', '../../../tests/native/wlr-vblank.c',  # preloaded into the tests' own sway or labwc (tests/lib/compositors.py)
        dependencies: [wls_dep, dependency('dl'), meson.get_compiler('c').find_library('m')])
    endif
  endif
endif

# the instance-GPU Vulkan filter (aosp/hals/graphics/vulkan/DeviceSelect.h): the header itself on the host, with a log.h stand-in
if vulkan_dep.found()
  executable('vulkan-select-test', '../../../tests/hals/vulkan-select-test.cpp', override_options: ['b_ndebug=false'],
    include_directories: include_directories('../../../tests/hals/include'), dependencies: [vulkan_dep, dependency('dl')])
  # ASTC/ETC2 emulation of the HAL (TextureEmulation.cpp, gfxstream's decoder) on the host's GPU
  vk_hal = '../../../aosp/hals/graphics/vulkan/'
  executable('vulkan-textures-test', ['../../../tests/hals/vulkan-textures-test.cpp', vk_hal + 'TextureEmulation.cpp', vk_hal + 'TextureCommands.cpp',
      vk_hal + 'gfxstream/vulkan/emulated_textures/compressed_image_info.cpp', vk_hal + 'gfxstream/vulkan/emulated_textures/gpu_decompression_pipeline.cpp', vk_hal + 'TextureDump.cpp'],
    include_directories: include_directories(vk_hal + 'gfxstream'), cpp_args: ['-Wno-missing-field-initializers', '-Wno-unused-parameter'],
    override_options: ['cpp_std=c++20'], dependencies: [vulkan_dep, dependency('dl')])
  executable('vulkan-astc-probe', ['../../../tests/hals/vulkan-astc-probe.cpp', vk_hal + 'TextureEmulation.cpp', vk_hal + 'TextureCommands.cpp',
      vk_hal + 'gfxstream/vulkan/emulated_textures/compressed_image_info.cpp', vk_hal + 'gfxstream/vulkan/emulated_textures/gpu_decompression_pipeline.cpp', vk_hal + 'TextureDump.cpp'],
    include_directories: include_directories(vk_hal + 'gfxstream'), cpp_args: ['-Wno-missing-field-initializers', '-Wno-unused-parameter'],
    override_options: ['cpp_std=c++20'], dependencies: [vulkan_dep, dependency('dl')])
endif
