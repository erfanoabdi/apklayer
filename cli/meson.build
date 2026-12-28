common = '../common'  # shared with the manager (manager/meson.build)
apklayer_cli = executable('apklayer', ['main.cpp', 'config.cpp', 'keymap.cpp', 'car.cpp', 'keymap_templates.cpp', 'util.cpp', 'layout.cpp', 'env.cpp', 'cds.cpp', 'jit.cpp', 'stack.cpp', 'build_props.cpp', 'stop.cpp', 'apps.cpp', 'digest_cache.cpp', 'desktop.cpp', 'filetypes.cpp', 'open.cpp','run.cpp', 'ui.cpp', 'steam_shortcut.cpp', 'adb.cpp', 'adb_auth.cpp', 'adb_services.cpp', 'adb_system.cpp', 'adb_relay.cpp', 'adb_instrument.cpp', 'spare.cpp', 'game_memory.cpp', 'manage.cpp', 'migrate.cpp', 'gpus.cpp', 'nested.cpp', 'gpu_loaders.cpp', 'vkprobe.cpp', 'logs.cpp', 'daemon.cpp', 'broker.cpp', 'sandbox.cpp', 'portal.cpp', 'providers.cpp', 'device_hals.cpp', 'autostart.cpp', 'unit.cpp', 'halium.cpp', 'datamove.cpp', 'encrypt.cpp', 'binder.cpp', 'flatpak.cpp', 'gamemode.cpp','purge.cpp', 'setup.cpp', 'gapps.cpp', 'webview.cpp','vpn.cpp', 'vpn_guard.cpp', common / 'proc.cpp', common / 'json.cpp', common / 'releases.cpp', common / 'fetch.cpp', common / 'backing.cpp', common / 'downloads.cpp'],
  # APKLAYER_LIB: where `meson install` puts the runtime (cli/layout.cpp: the source tree's CLI uses that install)
  # APKLAYER_PLUGINDIR: where third-party hardware plugins install (apklayer-plugin.pc's plugindir, docs/PLUGINS.md)
  cpp_args: ['-DAPKLAYER_VERSION="@0@"'.format(version), '-DAPKLAYER_LIB="@0@"'.format(pkg_lib), '-DAPKLAYER_PLUGINDIR="@0@"'.format(plugin_dir)],
  # libutil: openpty (adb.cpp's pty shell) is libutil's before glibc 2.34 (Sailfish OS 5's 2.30); later it is libc's and libutil an empty stub
  dependencies: [meson.get_compiler('cpp').find_library('util', required: false), dependency('threads')],
  include_directories: include_directories('../bridge/hals/include', '../common'), install: true, install_dir: pkg_lib / 'cli')

# the root half of the host-wide VPN (docs/VPN.md): run through pkexec where NetworkManager cannot make the TUN; polkit action names its path
executable('apklayer-vpn-helper', 'vpn_helper.cpp', install: true, install_dir: pkg_lib / 'cli')
configure_file(input: '../data/org.apklayer.vpn.policy.in', output: 'org.apklayer.vpn.policy', configuration: {'HELPER': pkg_lib / 'cli/apklayer-vpn-helper'},
  install: true, install_dir: get_option('datadir') / 'polkit-1/actions')
