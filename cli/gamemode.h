#pragma once
#include <string>
namespace apklayer {
int steamShortcut(const std::string& package);
int gamemodeManager();
void steamShortcutFields(const std::string& package, std::string& target, std::string& options);
int addToSteam(const std::string& package, const std::string& name, const std::string& steamDir);  // steam_shortcut.cpp
void shellGameMode(const std::string& path, bool on);
}
