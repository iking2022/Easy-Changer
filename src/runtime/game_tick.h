#pragma once

#include <cstdint>
#include <vector>

namespace GameTick {

// Installs the read-only CreateMove hook that updates hero models and skies at 10 Hz.
bool Init();

// Disables and removes the CreateMove hook after draining in-flight calls.
void Shutdown();

// Walks a CGameEntitySystem instance (inline chunk array at +0x10, stride 0x70)
// and collects client player pawn and sky entity pointers.
void CollectEntities(uintptr_t entitySystem,
                     std::vector<uintptr_t>& pawns,
                     std::vector<uintptr_t>& skies);

} // namespace GameTick
