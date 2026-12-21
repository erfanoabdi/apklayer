// `apklayer ui`: what uiautomator and `input` give a CI job on Android, for an app running in the instance (cli/ui.cpp).
#pragma once

#include "layout.h"
#include <string>
#include <vector>

namespace apklayer {

// args: <command> <package> [arguments...] (dump [-o FILE] | find | tap | longtap | swipe | text | key | back | wait | gone). 0 done, 1 failed.
int uiCommand(const Layout& layout, const Instance& instance, std::vector<std::string> args);

}  // namespace apklayer
