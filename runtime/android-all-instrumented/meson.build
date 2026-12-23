# the framework jar instrumented once (apklayer.tools.PreInstrument: the app JVMs' sandbox configuration, so their loader skips ~3600 classes; a method no
# shadow can take is called directly, not through invokedynamic: the framework jar is on its class path for the host's shadow provider),
# then the shim as in android-all/: a shim change does not instrument again. App JVMs take it while it is newer than its inputs (cli/env.cpp).
instrumented = custom_target('instrumented.jar', input: [framework_patched, overlay_jar, host_jar], output: 'instrumented.jar',
  command: [java, '-cp', ':'.join([overlay_jar.full_path(), host_jar.full_path(), sim_classes, robolectric, framework_patched.full_path()]), 'apklayer.tools.PreInstrument',
    '@INPUT0@', '@OUTPUT@'])
framework_instrumented = custom_target(framework_name, input: [instrumented, shim], output: framework_name,
  command: [jar_put, '@INPUT0@', '@OUTPUT@', shim_entries], build_by_default: true)
# installed by a plain copy: Meson repacks the manifest of a jar it installs, which moves every later entry off the 4-byte alignment PreInstrument gave it
# (AssetManager then copies the 20 MB resources.arsc into every JVM). A new inode, as running JVMs map the old one; not older than native-runtime.jar, or
# the CLI takes the plain jar (cli/env.cpp frameworkDependencyDir)
meson.add_install_script('sh', '-c', 'd="$MESON_INSTALL_DESTDIR_PREFIX/$1"; j="$d/aosp/android-all-instrumented/$(basename "$2")"; mkdir -p "${j%/*}" && ' +
  '{ cmp -s "$2" "$j" || cp --remove-destination "$2" "$j"; } && { [ "$j" -nt "$d/native-runtime.jar" ] || touch "$j"; } && ' +
  'ln -sfn "${j##*/}" "${j%/*}/android-all-current-robolectric-r0.jar"', 'sh',  # not install_symlink: it runs before the scripts and wants its target there
  fs.relative_to(native_dir, get_option('prefix')), framework_instrumented.full_path())
