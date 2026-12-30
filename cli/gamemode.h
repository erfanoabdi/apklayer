#pragma once
#include <cstdint>
#include <string>
namespace apklayer {
int steamShortcut(const std::string& package);
int gamemodeManager();
void steamShortcutFields(const std::string& package, std::string& target, std::string& options);
int addToSteam(const std::string& package, const std::string& name, const std::string& steamDir);  // steam_shortcut.cpp
void shellGameMode(const std::string& path, bool on);
// An app with frame generation starts: the shell prepares it before the window is there.
void shellPrepare(const std::string& path, uint32_t what);
}
