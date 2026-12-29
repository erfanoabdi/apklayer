// What an update needs to know: releases.json (the pages branch, written by the release workflow), this host's OS codename and CPU, version
// order, and the APK an F-Droid repository index offers for a package. No UI and no downloads here.
#pragma once

#include <string>
#include <vector>

namespace manager {

struct Asset {
    std::string url, sha256;
    long long size = 0, unpacked = 0;  // bytes of the file and, for a runtime bundle, of its contents (0: releases.json before 0.4.10 has none)
    bool found() const { return !url.empty(); }
};

struct Release {
    std::string version, date, notesUrl, runtimeVersion;
    int converterAbi = 0, dataFormat = 0;
    // for this host's target (packageTarget) and CPU, empty when the release has none: deb is that target's package (a deb, rpm or pacman one),
    // the click is Ubuntu Touch's (arm64 only)
    Asset deb, click, runtime;
    // the package this host updates with: the click where apklayer runs from one (packageFormat), else the deb
    const Asset& package(const std::string& format) const { return format == "click" ? click : deb; }
};

// "click" when the program at exe lives in a click (/opt/click.ubuntu.com/), else "deb"
std::string packageFormat(const std::string& exe);

// The releases.json key of this host's package: from the installed package's version ("0.5.28-1~trixie1" -> trixie, also on a derivative
// with a codename of its own and on Droidian, which names none; "-1.fc44" -> fc44), else os-release: sailfish, arch, VERSION_CODENAME
std::string packageTarget(const std::string& packageVersion, const std::string& osRelease = "/etc/os-release");
// $APKLAYER_RELEASES_URL, else the project's page
std::string releasesUrl();
// VERSION_CODENAME of os-release (the file is a parameter for the tests)
std::string osCodename(const std::string& osRelease = "/etc/os-release");
// this CPU's names in release keys: Debian's first (arm64, amd64), then the kernel's (aarch64, x86_64) when they differ
std::vector<std::string> cpuNames();
// Android's name of this CPU (arm64-v8a, x86_64)
std::string androidAbi();
// releases.json's latest release (or the newest of its list), with the deb and runtime of codename/cpus (empty when it has none); error: no release
Release parseLatest(const std::string& json, const std::string& codename, const std::vector<std::string>& cpus, std::string& error);
// -1, 0, 1 as a sorts before, with, after b: dotted numbers ("0.10" after "0.9"), and a version with a suffix ("0.2.0-rc1") before the same without
int compareVersions(const std::string& a, const std::string& b);

// The APK of package in an F-Droid repository index (index-v1.json): the suggested version, else the newest, for this ABI (arm64-v8a...).
struct IndexApk {
    std::string url, sha256;
    long long versionCode = 0;
};
IndexApk pickApk(const std::string& indexJson, const std::string& package, const std::string& abi, std::string& error);

}  // namespace manager
