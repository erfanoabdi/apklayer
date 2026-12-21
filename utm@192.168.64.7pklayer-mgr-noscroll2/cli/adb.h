// `apklayer adb on|off|status`: the instance as an adb device on 127.0.0.1 (cli/adb.cpp, adb_services.cpp, adb_auth.cpp; docs/UI-AUTOMATION.md).
#pragma once

#include "layout.h"
#include <string>
#include <vector>

namespace apklayer {

int adbCommand(const Layout& layout, const Instance& instance, const std::vector<std::string>& args);
// The hub's start: the server again when `adb on` was set (the setting file exists).
void adbStartIfOn(const Layout& layout, const Instance& instance);
// `stop`: the server's process (pid file), never by name.
void adbStop(const Instance& instance);

// adb_auth.cpp: ~/.android/adbkey.pub is the only key accepted. `token` is the 20 random bytes sent, `signature` the client's RSA signature of it.
bool adbAuthorized(const std::string& token, const std::string& signature);

// adb_services.cpp: runs in the forked child of one stream (stdin/stdout are the stream), returns its exit status. service: "shell:..", "exec:..", "sync:".
int adbService(const Layout& layout, const Instance& instance, const std::string& service);

}  // namespace apklayer
