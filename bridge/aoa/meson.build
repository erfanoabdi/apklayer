# apklayer-aoa: the Android Open Accessory gadget daemon (docs/ANDROID-AUTO.md, "Wired"), `apklayer car usb on` runs it as root
apklayer_aoa = executable('apklayer-aoa', 'apklayer-aoa.c', dependencies: dependency('threads'), install: true, install_dir: native_dir / 'bin')
# the manager's switch asks for the password through it (cli/car.cpp)
configure_file(input: '../../data/org.apklayer.car-usb.policy.in', output: 'org.apklayer.car-usb.policy', configuration: {'HELPER': native_dir / 'bin/apklayer-aoa'},
  install: true, install_dir: get_option('datadir') / 'polkit-1/actions')
