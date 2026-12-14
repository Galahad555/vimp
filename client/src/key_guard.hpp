// Keeps the game from seeing the keyboard while the vimp menu or chat is open.
//
// Runners (Vodka, LarpCity, Old Wolf / VIctory...) read the keyboard with
// USER32!GetAsyncKeyState and turn it into game input. We patch only the
// runner executable's import slot for that function (the same technique VISE
// Menu uses), so while the guard is active every key reads as "up" for the
// game. Our own module, VISE and other plugins are not affected.
// Keys that are still held when the guard turns off stay "up" for the game
// until they are released, so the Enter that sends a chat line does not also
// reach the game.
#pragma once

#include <string>

namespace vimp {

class KeyGuard {
public:
    // Returns a line for the log ("installed", or why not).
    std::string install();
    void uninstall();
    void set_active(bool active);
    bool installed() const;
};

} // namespace vimp
