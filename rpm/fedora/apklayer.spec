# The apklayer RPM for Fedora (44, 45, Rawhide; x86_64, aarch64; docs/RELEASES.md "The Fedora RPMs"): the deb's model (debian/rules) on Fedora's
# toolchain and libraries. Kept apart from Sailfish OS's spec (rpm/apklayer.spec) so the two show their differences side by side
# (`diff rpm/apklayer.spec rpm/fedora/apklayer.spec`). The Meson build and install with prefix /usr and without the Android half, which the
# per-user runtime bundle brings (`apklayer setup`). tools/release/fedora-rpm.sh builds it in a Fedora container with --define 'apklayer_version X'
# and --define 'apklayer_prebuilts <a joined prebuilts checkout>' and --define 'apklayer_slint <Slint from manager/fetch-slint.sh>'.
Name:           apklayer
Version:        %{apklayer_version}
Release:        1%{?dist}
Summary:        Run Android apps on Linux in Wayland windows
License:        AGPL-3.0-or-later
URL:            https://github.com/erfanoabdi/apklayer
Source0:        apklayer-%{version}.tar.gz
ExclusiveArch:  x86_64 aarch64
BuildRequires:  meson >= 1.3
BuildRequires:  ninja-build
BuildRequires:  gcc-c++
BuildRequires:  pkgconfig
BuildRequires:  python3
BuildRequires:  binutils
BuildRequires:  git
BuildRequires:  java-25-openjdk-devel
BuildRequires:  systemd-rpm-macros
BuildRequires:  pkgconfig(wayland-client)
BuildRequires:  pkgconfig(wayland-cursor)
BuildRequires:  pkgconfig(wayland-protocols)
BuildRequires:  pkgconfig(xkbcommon)
BuildRequires:  pkgconfig(cairo)
BuildRequires:  pkgconfig(libpng)
BuildRequires:  pkgconfig(libdrm)
BuildRequires:  pkgconfig(gbm)
BuildRequires:  pkgconfig(egl)
BuildRequires:  pkgconfig(glesv2)
BuildRequires:  pkgconfig(gio-2.0)
BuildRequires:  pkgconfig(libpulse-simple)
BuildRequires:  pkgconfig(libpipewire-0.3)
BuildRequires:  pkgconfig(gstreamer-app-1.0)
BuildRequires:  pkgconfig(gstreamer-video-1.0)
BuildRequires:  pkgconfig(gstreamer-audio-1.0)
BuildRequires:  pkgconfig(gstreamer-allocators-1.0)
BuildRequires:  pkgconfig(libelf)
BuildRequires:  pkgconfig(libbsd)
BuildRequires:  pkgconfig(libunwind)
BuildRequires:  pkgconfig(libinput)
# JDK 25 with jlink and jimage (the runtime's JDK image, tools/release/jdk-image.sh); /usr/lib/jvm/java-25-openjdk (cli/env.cpp findJava)
Requires:       java-25-openjdk-devel
Requires:       python3
# bridge/portal's D-Bus helpers (Bluetooth, location, settings) are PyGObject
Requires:       python3-gobject
Requires:       zip
Requires:       unzip
Requires:       zstd
# the runtime bundle's download (common/fetch.cpp); Fedora's wget is wget2-wget
Requires:       /usr/bin/wget
# the sandbox's app uids: newuidmap, usermod --add-subuids
Requires:       shadow-utils
Recommends:     mesa-demos
Recommends:     erofs-utils
Recommends:     vulkan-tools
Recommends:     polkit
Recommends:     xdg-utils
Recommends:     gstreamer1-plugins-good
Recommends:     gstreamer1-plugins-bad-free
Recommends:     gstreamer1-plugin-libav
%{?systemd_requires}

# Android's libraries (the runtime bundle brings them) have unversioned sonames, the host's are versioned: no requirement on any unversioned one,
# nor on bionic_translation's own (the package's libraries are private: none is offered to other packages). Fedora's rpm writes an unversioned
# soname bare (libc.so, libc.so(LIBC)(64bit)), not as Sailfish's libc.so()(64bit), and libstdc++_bio has a +
%global __provides_exclude_from ^%{_prefix}/lib/apklayer/.*$
%global __requires_exclude ^(lib[^ ]*\\.so($|\\()|lib[^ ]*_bio\\.so).*$
%global debug_package %{nil}
# %%install strips as dh_strip does, keeping libdl_bio's .symtab (it is /system/bin/linker64 to Android code, and PLT hook libraries read it)
%global __strip /bin/true
# the Android root and the bundled scripts keep their interpreters (Android's /system/bin/sh paths are not the host's)
%global __brp_mangle_shebangs_exclude_from ^%{_prefix}/lib/apklayer/.*$

%description
apklayer runs Android apps (APKs) as Linux processes: the app's dex code is converted to JVM classes once, Android's own native libraries run
through bionic_translation, and each app opens a Wayland window. This package holds the command line tool, the window shell, the native
runtime and apklayer-manager; the Android runtime bundle (Android's libraries and framework) is downloaded per user by apklayer-manager.

%package devel
Summary:        apklayer hardware plugin API (headers and pkg-config file)
Requires:       %{name}%{?_isa} = %{version}-%{release}

%description devel
Headers and apklayer-plugin.pc for building apklayer hardware plugins out of tree (docs/PLUGINS.md in the apklayer sources).

%prep
%setup -q

%build
# the flags the tree is built and tested with (meson's), as debian/rules does: the path layer and bionic_translation interpose symbols
export PATH=/usr/lib/jvm/java-25-openjdk/bin:$PATH
env -u CFLAGS -u CXXFLAGS -u CPPFLAGS -u LDFLAGS -u FFLAGS -u FCFLAGS -u RUSTFLAGS meson setup build --prefix=%{_prefix} --libdir=%{_lib} \
    -Dprebuilts=%{apklayer_prebuilts} -Dandroid_runtime=false -Dpackage_version=%{version}
ninja -C build %{?_smp_mflags}
env -u CFLAGS -u CXXFLAGS -u CPPFLAGS -u LDFLAGS -u FFLAGS -u FCFLAGS -u RUSTFLAGS meson setup build-manager manager --prefix=%{_prefix} -Dlibdir=lib/apklayer \
    -Dslint=%{apklayer_slint}
ninja -C build-manager %{?_smp_mflags} apklayer-manager

%install
export PATH=/usr/lib/jvm/java-25-openjdk/bin:$PATH
DESTDIR=%{buildroot} meson install -C build --skip-subprojects --no-rebuild --quiet
DESTDIR=%{buildroot} meson install -C build-manager --no-rebuild --quiet
install -D -m644 debian/instances %{buildroot}%{_sysconfdir}/apklayer/instances
# kernel binder only (apklayer binder kernel): the userspace binder, the default, needs no unit; `systemctl enable --now apklayer-binder` turns it on
install -D -m644 debian/apklayer.apklayer-binder.service %{buildroot}%{_unitdir}/apklayer-binder.service
# the per-app sandbox (cli/sandbox.cpp): the AppArmor profile (put in place by %%post where AppArmor knows userns rules), render nodes for app
# uids, apklayerd's user unit, on for every user by its preset (as the deb's dh_installsystemduser)
install -d %{buildroot}%{_datadir}/apklayer/apparmor
sed 's#@NAME@##; s#@BIN@#/usr/lib/apklayer/cli/apklayer#' tools/host-setup/apklayer.apparmor > %{buildroot}%{_datadir}/apklayer/apparmor/apklayer
install -D -m644 tools/host-setup/70-apklayer-render.rules %{buildroot}%{_udevrulesdir}/70-apklayer-render.rules
install -D -m644 tools/host-setup/apklayerd.service %{buildroot}%{_userunitdir}/apklayerd.service
install -d %{buildroot}%{_userpresetdir}
echo 'enable apklayerd.service' > %{buildroot}%{_userpresetdir}/80-apklayer.preset
# the Lomiri content hub peer is Ubuntu Touch's
rm -f %{buildroot}%{_datadir}/applications/apklayer-share.desktop
rm -rf %{buildroot}%{_datadir}/lomiri-content-hub
# the audio backends are `required: false` in meson: a build without libpulse or libpipewire must fail here, not ship without one
for b in pulse pipewire; do test -n "$(find %{buildroot} -name libapklayer-audio-$b.so)" || { echo "libapklayer-audio-$b.so missing: install BuildRequires"; exit 1; }; done
# strip as dh_strip does, all ELF files but libdl_bio
find %{buildroot} -type f ! -name 'libdl_bio*' | while read -r f; do
    [ "$(head -c4 "$f" | od -An -tx1 | tr -d ' ')" = 7f454c46 ] && strip --strip-unneeded "$f" 2>/dev/null || true
done
# no link of the package may dangle or point into the build root (the Sailfish RPM's libjavacore.so did)
APKLAYER_BUILD_ROOT=%{_builddir} sh tools/check-runtime-links.sh %{buildroot}

%post
# the sandbox's host side, as debian/apklayer.postinst (Fedora has no AppArmor unless installed: the profile is copied only where it knows userns rules)
if [ -e /etc/apparmor.d/abi/4.0 ]; then
    cp %{_datadir}/apklayer/apparmor/apklayer /etc/apparmor.d/apklayer
    if [ -d /sys/kernel/security/apparmor ] && command -v apparmor_parser >/dev/null; then apparmor_parser -r -T -W /etc/apparmor.d/apklayer || :; fi
fi
getent passwd | awk -F: '$3 >= 1000 && $3 < 60000 && $7 !~ /(nologin|false)$/ {print $1}' | while read -r u; do
    grep -q "^$u:" /etc/subuid 2>/dev/null || usermod --add-subuids 100000-165535 "$u" || :
    grep -q "^$u:" /etc/subgid 2>/dev/null || usermod --add-subgids 100000-165535 "$u" || :
done
if [ -d /run/udev ]; then udevadm control --reload || :; udevadm trigger --subsystem-match=drm --action=change || :; fi
%systemd_user_post apklayerd.service
# an update leaves running instances on the old programs (the manager's Update stops them); a package manager must not stop a user's apps
if [ "$1" -gt 1 ] && pgrep -x apklayer-shell >/dev/null 2>&1; then echo "apklayer: updated; running instances keep the old programs until stopped: run 'apklayer stop' (and 'apklayer --instance ID stop' for each other instance), or log out" >&2; fi || :

%preun
%systemd_user_preun apklayerd.service

%postun
# the AppArmor profile %%post put in place goes with the package (rpm does not know the copy)
if [ "$1" -eq 0 ] && [ -e /etc/apparmor.d/apklayer ]; then
    if [ -d /sys/kernel/security/apparmor ] && command -v apparmor_parser >/dev/null; then apparmor_parser -R /etc/apparmor.d/apklayer 2>/dev/null || :; fi
    rm -f /etc/apparmor.d/apklayer
fi

%files
%{_bindir}/apklayer
%{_bindir}/apklayer-manager
%{_datadir}/applications/apklayer-manager.desktop
%{_datadir}/mime/packages/apklayer.xml
%{_prefix}/lib/apklayer
%{_datadir}/apklayer
%{_datadir}/icons/hicolor/*/apps/apklayer.*
%{_datadir}/desktop-directories/apklayer.directory
%{_datadir}/polkit-1/actions/org.apklayer.car-usb.policy
%{_datadir}/polkit-1/actions/org.apklayer.vpn.policy
%config(noreplace) %{_sysconfdir}/xdg/menus/applications-merged/apklayer.menu
%{_unitdir}/apklayer-binder.service
%{_userunitdir}/apklayerd.service
%{_userpresetdir}/80-apklayer.preset
%{_udevrulesdir}/70-apklayer-render.rules
%config(noreplace) %{_sysconfdir}/apklayer/instances

%files devel
%{_includedir}/apklayer
%{_libdir}/pkgconfig/apklayer-plugin.pc
