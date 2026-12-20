# Android Auto through apklayer: feasibility spike (2026-12-20)

Question: can apklayer be the phone side (Google's Android Auto, `com.google.android.projection.gearhead`) on Ubuntu Touch/Halium, over USB or Bluetooth+WiFi?
Verdict: not proven, nothing runs yet. Blocked first by Gearhead not being obtainable from the sources the project uses; then by four missing platform pieces.

## What was run (Parallels VM, aarch64 Ubuntu 24.04)
- Gearhead: not in `data/downloads.json` (GApps superlite = Services Framework, Play services, Play Store, sync adapters; microG; F-Droid). It is a Play/APKMirror-only app, so it was not installed and no start/log test was possible.
- Headunit counterpart: f1xpl/aasdk (`development`, GPL-3, frozen since 2018; USB AOAP + TCP, SSL, all channels) cloned and built with Ubuntu 24.04's Boost 1.83/protobuf 3: the protobuf part builds, the library fails (`Promise.hpp` base class error, `strand::get_io_service` removed from Boost.Asio). It needs Boost <= 1.69 or a port (maintained forks exist, e.g. openDsh's; the Rust crate `android-auto` has a wireless head-unit; gartnera/headunit is the Mazda CMU port, AGPL, GStreamer/SDL based). Not tried further: with no phone-side app there is nothing to handshake with.
- So the AAP handshake (version request, SSL, service discovery) was NOT exercised; no claim about how far it gets.
- Parallels cleaned: tree, cmake and boost dev packages removed.

## Protocol facts (from project READMEs/wikis, not tested here)
- Wired: the car acts as USB host and sends AOA control requests (VID/PID 18d1:2d00/2d01 after the switch to accessory mode, strings manufacturer/model/description/version/URI/serial); the phone needs the gadget function `accessory` (f_accessory, `/sys/class/android_usb` or configfs `functions/accessory.gs2`), which exists in Android common kernels; whether a given Halium kernel has it is unchecked (phones unreachable).
- Wireless: phone connects over Bluetooth RFCOMM (Android Auto Wireless profile, own UUID, plus HFP), the car sends WiFi start request with its AP SSID/key/BSSID, the phone joins the car's AP and opens TCP to the car on port 5288 (the phone is TCP client, car runs the server). Then the same AAP as wired: version request, TLS handshake, service discovery, channels (video H.264, audio, mic, input/touch, sensors, Bluetooth, media status, navigation).
- Gearhead needs (public knowledge, partly unverified): Google Play services with Car/projection APIs and its CarProjection permissions (signature/privileged on stock; Android 10+ ships it as a system app, community stubs `android-auto-stub` for custom ROMs/microG), UsbManager accessory, BluetoothAdapter/RFCOMM, WifiManager, VirtualDisplay + MediaCodec encoder for the projected screen. microG does not support it; the reported success on custom ROMs was as a system app with stubs. With Google's own GMS from `--gapps` it is untested.
- Legal: using Google's app against its ToS/licensing on a non-certified device is a risk; not evaluated further.

## Gap list, ordered by effort (apklayer today)
1. Obtain Gearhead (an APK source decision for the owner; arm64, plus its stub/privileged-permission setup).
2. Wireless Bluetooth: RFCOMM server sockets exist (`ShadowHostBluetoothServerSocket`, BlueZ Profile API); the car-specific profile record/UUID and HFP side are untested. Parked in `docs/NOTPLAN.md` (BT peripheral/HFP).
3. WiFi: Gearhead must join the car's AP (WifiManager network suggestions/WifiNetworkSpecifier) or the host must; apklayer has no WiFi stack beyond the host's, so the host would join and report it.
4. VirtualDisplay capture to the video channel: `aosp/hals/graphics/vdisplay/VirtualDisplay.cpp` exists; MediaProjection/encoder path unverified.
5. Audio out/mic, touch input, sensor (GNSS, speed, night) channels: providers exist for sensors/GNSS/audio; input from the car needs mapping to injected touch.
6. USB accessory mode (wired): needs the f_accessory gadget on the Halium kernel and an AOA-aware UsbManager accessory shadow; `ShadowHostUsbManager` is host-mode only; "USB accessory" is parked in `docs/NOTPLAN.md`.
