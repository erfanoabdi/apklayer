// While a game runs, its instance keeps no spare JVM (cli/spare.h): ~150 MB held for a next launch that waits for the game's end.
#pragma once

#include <string>

#include "layout.h"

namespace apklayer {

// Whether the package counts as a game: the setting game-memory (on, off), else game mode or a game engine among its libraries (few games
// declare themselves one in their manifest).
bool isGame(const Layout& layout, const std::string& package);
// Marks the instance as running a game until the descriptor is closed or this process ends, however it ends. -1: no lock.
int holdGame(const Instance& instance);
bool gameRunning(const Instance& instance);

}  // namespace apklayer
