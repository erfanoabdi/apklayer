# The runtime's Java side against the prebuilts' Robolectric and framework (common/ of the prebuilts branch), into the native dir:
# host classes, the Robolectric overlay with the JNI shim (native-runtime.jar), the java.base patch; with android_runtime also the Android half
# (android-all/: the framework jar with the shim, android-all-instrumented/: the same instrumented once, android-root/, the Robolectric jars).
run_command(python, files('../tools/check-hub-protocol.py'), check: true)  # parallel branches gave two HubProtocol codes the same number twice
pc = prebuilts / 'common'
robolectric = pc / 'Robolectric_all.jar'
sim_classes = pc / 'sim-classes'
framework_name = 'android-all-16-robolectric-13921718.jar'
framework = pc / framework_name
foreach f : [robolectric, framework]
  if not fs.is_file(f)
    error('-Dprebuilts=' + prebuilts + ' has no ' + f + ' (a joined checkout of the prebuilts branch: sh <prebuilts>/join-parts.sh)')
  endif
endforeach
java_files = 'cd "$MESON_SOURCE_ROOT/$MESON_SUBDIR" && find "$1" -type f ! -name "._*" | sort'
overlay_sources = files(run_command('sh', '-c', java_files, 'sh', 'patches', check: true).stdout().strip().split('\n'))
robolectric_patches = files(run_command('sh', '-c', java_files, 'sh', '../patches/robolectric', check: true).stdout().strip().split('\n'))
simulator = deps['libs/simulator-4.17.jar']
shim_entries = ['native/linux/x86_64/libandroid_runtime.so=@INPUT1@', 'native/linux/aarch64/libandroid_runtime.so=@INPUT1@']

# the host (runtime/host): -sourcepath runtime/patches -implicit:none checks the overlay classes it calls (WindowOrder) from their sources; they
# come from native-runtime.jar at run time. The tree's simulator predates the FrameListener split: those two classes come from the pinned simulator.
host_jar = custom_target('host-classes.jar',
  input: files(run_command('sh', '-c', java_files, 'sh', 'host', check: true).stdout().strip().split('\n')) + [simulator, dex2jvm_jar],
  depend_files: overlay_sources, output: 'host-classes.jar',
  command: [javac_jar, '@OUTPUT@', '@PRIVATE_DIR@', '--cp', ':'.join([sim_classes, robolectric, framework, dex2jvm_jar.full_path()]),
    '--extract', simulator, 'org/robolectric/simulator/FrameListener.class', 'org/robolectric/simulator/ScreenUpdateHandler.class',
    '--resources', meson.current_source_dir() / 'host/resources',
    '--javac=--add-exports=java.base/sun.net.util=ALL-UNNAMED', '--javac=--add-exports=java.base/jdk.internal.misc=ALL-UNNAMED', '--javac=--add-exports=java.base/sun.security.tools.keytool=ALL-UNNAMED',
    '--javac=--add-exports=java.base/sun.security.x509=ALL-UNNAMED', '--javac=-sourcepath', '--javac=' + meson.current_source_dir() / 'patches',
    '--javac=-implicit:none', meson.current_source_dir() / 'host/java'],
  install: true, install_dir: native_dir / 'aosp')
host_cp = host_jar.full_path() + ':' + robolectric

# the tree's Robolectric files patches/robolectric changes (external/robolectric at its REVISION, the prebuilts' robolectric-src) and runtime/patches
overlay_jar = custom_target('overlay.jar', input: overlay_sources, depend_files: robolectric_patches, output: 'overlay.jar',
  command: [javac_jar, '@OUTPUT@', '@PRIVATE_DIR@', '--cp', robolectric + ':' + framework, '--patched', pc / 'robolectric-src', 'robolectric',
    meson.current_source_dir() / 'patches'])

# java.base members Android's native libraries look up (apklayer.host.JdkPatch): the JVM runs with --patch-module java.base=<native>/jdk-patch
jdk_patch = custom_target('jdk-patch', input: host_jar, output: 'jdk-patch',
  command: ['sh', '-c', 'rm -rf "$1" && exec "$2" -cp "$3" apklayer.host.JdkPatch "$1"', 'sh', '@OUTPUT@', java, host_cp],
  install: true, install_dir: native_dir)
# an install adds and replaces, it never removes: classes no longer built would stay in the installed jdk-patch (and in the JDK image made from it)
meson.add_install_script('sh', '-c', 'd="$MESON_INSTALL_DESTDIR_PREFIX/$1/jdk-patch"; cd "$d" 2>/dev/null && find . -type f | while read -r f; do [ -e "$2/jdk-patch/$f" ] || rm -f "$f"; done; exit 0',
  'sh', fs.relative_to(native_dir, get_option('prefix')), meson.current_build_dir())

# @CriticalNative methods (apklayer.host.CriticalNatives) of the framework's javac output (the prebuilts' javac-shards), plus the ones of classes
# the shards lack (bridge/native/critical-natives-extra.txt)
shards = run_command('sh', '-c', 'ls "$1" | grep -E "^framework\\.jar[0-9]+$" | sed "s|^|$1/|"', 'sh', pc / 'javac-shards', check: true).stdout().split()
if shards.length() == 0
  error(pc / 'javac-shards has no framework.jar<N> (the framework\'s javac output, tools/stage)')
endif
critical_list = custom_target('critical-natives.list', input: host_jar, depend_files: shards, output: 'critical-natives.list',
  command: [java, '-cp', host_cp, 'apklayer.host.CriticalNatives', '@OUTPUT@', shards])
critical = custom_target('critical-natives.txt', input: [critical_list, '../bridge/native/critical-natives-extra.txt'], output: 'critical-natives.txt',
  command: ['sh', '-c', 'cat "$1" "$2" | awk \'!seen[$0]++\' > "$3"', 'sh', '@INPUT0@', '@INPUT1@', '@OUTPUT@'])

# apklayer patch (docs/PATCHES.md): Robolectric's loader refuses Linux aarch64; the patched class wins over Robolectric_all.jar's
custom_target('native-runtime.jar', input: [overlay_jar, shim, critical], output: 'native-runtime.jar',
  command: [jar_put, '@INPUT0@', '@OUTPUT@', shim_entries, 'critical-natives.txt=@INPUT2@'], install: true, install_dir: native_dir)

# Selected libcore overlays must reach both raw and preinstrumented framework jars.
# The sandbox gives its framework resource provider priority over native-runtime.jar.
framework_patched = custom_target('framework-patched.jar', input: [framework, overlay_jar], output: 'framework-patched.jar',
  command: [jar_put, '@INPUT0@', '@OUTPUT@',
    'dalvik/system/PathClassLoader.class=@@INPUT1@', 'dalvik/system/DelegateLastClassLoader.class=@@INPUT1@','dalvik/system/BaseDexClassLoader.class=@@INPUT1@',
    'dalvik/system/BaseDexClassLoader$Reporter.class=@@INPUT1@', 'dalvik/system/BaseDexClassLoader$ResourceEnumeration.class=@@INPUT1@',
    'com/android/org/conscrypt/NativeCryptoJni.class=@@INPUT1@', 'com/android/org/conscrypt/OpenSSLECGroupContext.class=@@INPUT1@', 'com/android/org/conscrypt/OpenSSLXDHKeyPairGenerator.class=@@INPUT1@', 'com/android/org/conscrypt/OpenSSLEvpCipher.class=@@INPUT1@'])

if get_option('android_runtime')
  subdir('android-all')
  subdir('android-all-instrumented')
  install_symlink('Robolectric_all.jar', pointing_to: robolectric, install_dir: native_dir / 'aosp')
  install_symlink('sim-classes', pointing_to: sim_classes, install_dir: native_dir / 'aosp')
  # Google ANGLE Android EGL/GLES binaries (runtime/angle/README.md); available for x86_64 and x86 guest processes.
  if not arm32_only and host_machine.cpu_family() == 'x86_64'
    foreach abi : ['lib64', 'lib']
      install_data(files('angle/vendor/' + abi + '/egl/libEGL_angle.so',
                         'angle/vendor/' + abi + '/egl/libGLESv1_CM_angle.so',
                         'angle/vendor/' + abi + '/egl/libGLESv2_angle.so'),
      install_dir: native_dir / 'android-root/system' / abi)
    endforeach
  endif
  # the runtime's JDK image with the java.base patch built in, for class data sharing (a no-op while it is current; the deb's: setup-runtime.sh)
  meson.add_install_script('sh', '-c', 'exec sh "$1" "$2" "$MESON_INSTALL_DESTDIR_PREFIX/$3"', 'sh', meson.project_source_root() / 'tools/release/jdk-image.sh',
    java.full_path(), fs.relative_to(native_dir, get_option('prefix')))
  # the install's android-libs link is declared in the top-level meson.build, before bridge/native (install order)
  # the files Android processes read at fixed paths: the prebuilts' and apklayer's own (bridge/native/android-root, which wins). Copied as cp -a
  # does: Meson's install_subdir fails on the tree's links (data/media/0, links to the libraries)
  # chmod: cp -a keeps the prebuilts' modes, and a read-only tree (a distribution's package build
  # serves one from its store) would leave apklayer's own files nowhere to go
  meson.add_install_script('sh', '-c', 'd="$MESON_INSTALL_DESTDIR_PREFIX/$1" && mkdir -p "$d" && cp -au --remove-destination "$2/." "$d/" && ' +
    'chmod -R u+w "$d" && cp -r --remove-destination "$3/." "$d/"', 'sh', fs.relative_to(native_dir / 'android-root', get_option('prefix')),
    prebuilts / cpu / 'android-root', meson.project_source_root() / 'bridge/native/android-root')
  runtime_version = fs.read('../tools/release/versions').split('runtime=')[1].strip()
  configure_file(output: 'runtime.json', command: [python, '-c', 'import json, sys; json.dump({"version": sys.argv[1], "cpu": sys.argv[2], "built": True}, open(sys.argv[3], "w"))',
    runtime_version, cpu, '@OUTPUT@'], install: true, install_dir: native_dir)
endif
