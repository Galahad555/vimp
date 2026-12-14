// Body pose copy: a hook on the game's bone-driver job (it runs for every
// animated ped, on worker threads, before the skeleton is built). For the
// local player it reads the bones the animation set; for copies of other
// players it writes the received bones in, so the game builds that pose and
// works out muscles and clothes from it itself.
//
// Addresses are for game build 1.0.2.1 (from the VISE skeleton notes, checked
// against the running game); every function's first bytes are compared
// before use, and nothing is hooked or called when they differ.
#pragma once

#include "vimp/game.hpp"

#include <cstdint>
#include <string>

namespace vimp::pose {

// Hooks the job. Returns false (and says why in err) when the game's code is
// not the expected one; then pose copy stays off.
bool install(uint64_t image_base, uint64_t image_size, std::string& err);
void uninstall();
bool installed();

// The skeleton the game keeps for a ped (0 when none).
void* skeleton_of(EntityRef ped);
// Hash of a skeleton's layout (bone count and parents); 0 when unreadable.
uint32_t rig_of(void* skeleton);

// Which skeleton is the local player's (0 = none).
void set_local(void* skeleton, uint32_t rig);
// The local player's latest captured pose; false when none since the last call.
bool take_local(IGame::Pose& out);

// Copies: the pose to write into a skeleton, or stop writing it.
void set_copy(void* skeleton, const IGame::Pose& pose);
void clear_copy(void* skeleton);

// For the log: how often the hook ran, matched the local skeleton, wrote copies.
std::string stats();

} // namespace vimp::pose
