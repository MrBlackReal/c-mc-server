#pragma once

#include <optional>

#include "core/direction.hpp"
#include "world/phys/vec3.hpp"

namespace mc {

class ServerLevel;

// Where a player can stand after leaving a bed or respawning at one (net.minecraft.world.entity.
// vehicle.DismountHelper and the stand-up searches of AbstractBedBlock and RespawnAnchorBlock).
namespace dismount {

// DismountHelper.findSafeDismountLocation for a player at `pos`: on the floor there, with room for
// a standing player; `checkDangerous` skips fire, lava, cactus and the like.
std::optional<Vec3> findSafeDismountLocation(ServerLevel& level, BlockPos pos, bool checkDangerous);
// AbstractBedBlock.findStandUpPosition
std::optional<Vec3> bedStandUpPosition(ServerLevel& level, BlockPos bed, Direction forward, float yaw);
// RespawnAnchorBlock.findStandUpPosition
std::optional<Vec3> anchorStandUpPosition(ServerLevel& level, BlockPos anchor);

} // namespace dismount
} // namespace mc
