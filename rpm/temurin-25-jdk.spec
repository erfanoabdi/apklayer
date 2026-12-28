# Eclipse Temurin's OpenJDK 25 for Sailfish OS, which has no Java (docs/HALIUM.md "Building for Sailfish OS"): Adoptium's own Linux aarch64 build,
# runs on Sailfish's glibc 2.30 as it is (checked on the Quintus); repackaged (without lib/src.zip) at Adoptium's RPM path (/usr/lib/jvm/temurin-25-jdk,
# where apklayer looks for it). Its AWT/X11 and ALSA libraries are unused by apklayer (headless) and need libraries Sailfish lacks: no automatic
# requirements, and nothing it carries is offered to other packages.
Name:           temurin-25-jdk
Version:        25.0.5
Release:        10
Summary:        Eclipse Temurin OpenJDK 25 (Adoptium build)
License:        GPL-2.0-only WITH Classpath-exception-2.0
URL:            https://adoptium.net
Source0:        OpenJDK25U-jdk_aarch64_linux_hotspot_25.0.5_8.tar.gz
ExclusiveArch:  aarch64
AutoReqProv:    no
Provides:       java-25-headless
%global debug_package %{nil}
%global __os_install_post %{nil}

%description
OpenJDK 25 as Eclipse Temurin builds it, for apklayer on Sailfish OS.

%prep
%setup -q -n jdk-%{version}+8

%install
mkdir -p %{buildroot}/usr/lib/jvm/temurin-25-jdk
cp -a . %{buildroot}/usr/lib/jvm/temurin-25-jdk/
# the Java sources (51 MB) on a phone's small system partition: nothing reads them
rm %{buildroot}/usr/lib/jvm/temurin-25-jdk/lib/src.zip
# nor these (58 MB): javac --release's signatures, and the class data archives for heaps above 32 GB and for compact object headers (off)
rm %{buildroot}/usr/lib/jvm/temurin-25-jdk/lib/ct.sym %{buildroot}/usr/lib/jvm/temurin-25-jdk/lib/server/classes_*.jsa

%files
/usr/lib/jvm/temurin-25-jdk
