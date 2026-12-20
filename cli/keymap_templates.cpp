// The profile templates of `apklayer keymap template <package> <name>` (docs/KEYMAP.md "Gamepad profiles"): a gamepad (Steam Deck layout) for a touch-only
// game in landscape: the sticks and the D-pad on the left thumb's side, the buttons where a touch game keeps its buttons, the back paddles (L4 R4 L5 R5)
// on what a thumb cannot reach. Start turns the mapping on and off, Back+Start is the pad editor; `auto on` starts it on (no keyboard to press F8).
#include "keymap.h"

namespace apklayer {

namespace {
const struct { const char* name; const char* text; } kTemplates[] = {
    {"fps",
     "toggle pad-start\nauto on\n"
     "stick pad-l 0.14 0.68 0.10\n"          // move
     "look pad-r 0.72 0.45 0.15 1.0\n"       // camera: the right stick drags a finger on the view
     "hold pad-rt 0.90 0.60\n"               // fire
     "tap pad-lt 0.80 0.78\n"                // aim down sights
     "tap pad-a 0.92 0.80\n"                 // jump
     "tap pad-b 0.84 0.90\n"                 // crouch
     "tap pad-x 0.70 0.82\n"                 // reload
     "tap pad-y 0.76 0.64\n"                 // switch weapon
     "tap pad-rb 0.62 0.12\n"                // grenade
     "tap pad-lb 0.50 0.12\n"                // melee
     "hold pad-l3 0.08 0.88\n"               // sprint
     "tap pad-dup 0.45 0.08\n" "tap pad-dright 0.55 0.08\n" "tap pad-ddown 0.65 0.08\n" "tap pad-dleft 0.35 0.08\n"  // weapon slots
     "tap pad-p1 0.92 0.80\n" "tap pad-p2 0.84 0.90\n" "tap pad-p3 0.70 0.82\n" "tap pad-p4 0.76 0.64\n"},  // paddles repeat A B X Y
    {"moba",
     "toggle pad-start\nauto on\n"
     "stick pad-l 0.14 0.68 0.10\n"          // move
     "stick pad-r 0.88 0.80 0.09\n"          // the attack button dragged: aim
     "tap pad-a 0.74 0.88\n" "tap pad-b 0.80 0.66\n" "tap pad-x 0.64 0.80\n" "tap pad-y 0.90 0.58\n"  // abilities
     "tap pad-rb 0.70 0.66\n"                // ultimate
     "tap pad-lb 0.56 0.88\n"                // summoner spell
     "tap pad-rt 0.94 0.90\n"                // recall
     "tap pad-lt 0.06 0.50\n"                // shop
     "tap pad-dup 0.50 0.10\n" "tap pad-ddown 0.50 0.20\n" "tap pad-dleft 0.40 0.15\n" "tap pad-dright 0.60 0.15\n"  // quick chat, ping
     "tap pad-p1 0.74 0.88\n" "tap pad-p2 0.80 0.66\n"},
    {"racing",
     "toggle pad-start\nauto on\n"
     "stick pad-l 0.18 0.70 0.12\n"          // steering wheel
     "hold pad-rt 0.88 0.76\n"               // gas
     "hold pad-lt 0.76 0.82\n"               // brake
     "tap pad-a 0.92 0.56\n"                 // nitro
     "hold pad-x 0.64 0.84\n"                // handbrake
     "tap pad-y 0.50 0.10\n"                 // change camera
     "tap pad-b 0.08 0.80\n"                 // reverse
     "tap pad-rb 0.62 0.20\n" "tap pad-lb 0.38 0.20\n"  // gear up, down
     "tap pad-dleft 0.30 0.88\n" "tap pad-dright 0.40 0.88\n"  // look back, horn
     "tap pad-p1 0.92 0.56\n" "tap pad-p2 0.64 0.84\n"},
    {"platformer",
     "toggle pad-start\nauto on\n"
     "stick pad-l 0.14 0.72 0.10\n"          // move: the stick or the D-pad
     "joystick pad-dup pad-ddown pad-dleft pad-dright 0.14 0.72 0.10\n"
     "tap pad-a 0.90 0.78\n"                 // jump
     "tap pad-x 0.80 0.86\n"                 // attack
     "tap pad-b 0.84 0.64\n"                 // dash
     "tap pad-y 0.74 0.70\n"                 // special
     "tap pad-rb 0.92 0.46\n" "tap pad-lb 0.06 0.46\n"
     "tap pad-p1 0.90 0.78\n" "tap pad-p2 0.84 0.64\n"},
};
}  // namespace

const char* keymapTemplate(const std::string& name) {
    for (const auto& t : kTemplates) if (name == t.name) return t.text;
    return nullptr;
}

std::vector<std::string> keymapTemplateNames() {
    std::vector<std::string> v;
    for (const auto& t : kTemplates) v.push_back(t.name);
    return v;
}

}  // namespace apklayer
