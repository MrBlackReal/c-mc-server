#include "world/entity/dismount_helper.hpp"

#include <cmath>
#include <numbers>
#include <tuple>
#include <utility>
#include <vector>

#include "generated/behaviour.hpp"
#include "generated/blocks.hpp"
#include "server/level/server_level.hpp"
#include "world/level/block/block_state.hpp"

namespace mc::dismount {

namespace {
namespace bs = blocks;

// EntityType.isBlockDangerous for a player (not fire immune, no immune_to blocks).
bool dangerous(BlockStateId st) {
    uint32_t b = bs::blockOf(st);
    bool burning = bs::stateHasTag(st, "minecraft:fire") || (bs::flags(st) & bs::kLava) || b == gen::block::MAGMA_BLOCK ||
                   (bs::stateHasTag(st, "minecraft:campfires") && bs::getBool(st, "lit")) || b == gen::block::LAVA_CAULDRON;
    return burning || b == gen::block::WITHER_ROSE || b == gen::block::SWEET_BERRY_BUSH || b == gen::block::CACTUS || b == gen::block::POWDER_SNOW;
}

// The top of DismountHelper.nonClimbableShape (climbable blocks and open trapdoors count as empty),
// -1 for an empty shape.
double shapeTop(BlockStateId st) {
    if (bs::stateHasTag(st, "minecraft:climbable") || (bs::isInstance(bs::blockOf(st), "TrapDoorBlock") && bs::getBool(st, "open"))) return -1.0;
    double m = -1.0;
    for (const auto& b : gen::kShapes[gen::kStateShape[st]]) m = std::max<double>(m, b.maxY);
    return m;
}
} // namespace

std::optional<Vec3> findSafeDismountLocation(ServerLevel& level, BlockPos p, bool checkDangerous) {
    BlockStateId st = level.getBlockState(p);
    if (checkDangerous && dangerous(st)) return std::nullopt;
    double floor = shapeTop(st); // CollisionGetter.getBlockFloorHeight
    if (floor < 0) {
        double below = shapeTop(level.getBlockState(p.below()));
        floor = below >= 1.0 ? below - 1.0 : -INFINITY;
    }
    if (std::isinf(floor) || floor >= 1.0) return std::nullopt; // isBlockFloorValid
    if (checkDangerous && floor <= 0.0 && dangerous(level.getBlockState(p.below()))) return std::nullopt;
    Vec3 at{p.x + 0.5, p.y + floor, p.z + 0.5};
    AABB box{at.x - 0.3, at.y, at.z - 0.3, at.x + 0.3, at.y + 1.8, at.z + 0.3}; // the player's standing size
    for (const auto& b : level.collisionBoxes(box))
        if (b.intersects(box)) return std::nullopt;
    if (bs::stateHasTag(st, "minecraft:invalid_spawn_inside") || bs::stateHasTag(level.getBlockState(p.above()), "minecraft:invalid_spawn_inside"))
        return std::nullopt;
    return at; // (no world border yet)
}

std::optional<Vec3> bedStandUpPosition(ServerLevel& level, BlockPos bed, Direction forward, float yaw) {
    Direction right = direction::clockWise(forward);
    float rad = yaw * std::numbers::pi_v<float> / 180.0f; // Direction.isFacingAngle
    bool facing = direction::stepX(right) * -std::sin(rad) + direction::stepZ(right) * std::cos(rad) > 0;
    Direction side = facing ? direction::opposite(right) : right;
    int sx = direction::stepX(side), sz = direction::stepZ(side), fx = direction::stepX(forward), fz = direction::stepZ(forward);
    std::vector<std::pair<int, int>> offsets = {{sx, sz}, {sx - fx, sz - fz}, {sx - fx * 2, sz - fz * 2}, {-fx * 2, -fz * 2},
                                                {-sx - fx * 2, -sz - fz * 2}, {-sx - fx, -sz - fz}, {-sx, -sz}, {-sx + fx, -sz + fz},
                                                {fx, fz}, {sx + fx, sz + fz}};
    bool bunk = bs::isInstance(bs::blockOf(level.getBlockState(bed.below())), "BedBlock");
    std::vector<std::pair<int, int>> above = {{0, 0}, {-fx, -fz}};
    if (!bunk) offsets.insert(offsets.end(), above.begin(), above.end()); // bedStandUpOffsets
    auto atOffsets = [&](BlockPos base, const std::vector<std::pair<int, int>>& offs, bool checkDangerous) -> std::optional<Vec3> {
        for (auto [ox, oz] : offs)
            if (auto v = findSafeDismountLocation(level, {base.x + ox, base.y, base.z + oz}, checkDangerous)) return v;
        return std::nullopt;
    };
    if (!bunk) {
        if (auto v = atOffsets(bed, offsets, true)) return v;
        return atOffsets(bed, offsets, false);
    }
    for (auto [base, offs, check] : {std::tuple{bed, offsets, true}, std::tuple{bed.below(), offsets, true}, std::tuple{bed, above, true},
                                     std::tuple{bed, offsets, false}, std::tuple{bed.below(), offsets, false}, std::tuple{bed, above, false}})
        if (auto v = atOffsets(base, offs, check)) return v;
    return std::nullopt;
}

std::optional<Vec3> anchorStandUpPosition(ServerLevel& level, BlockPos anchor) {
    // RESPAWN_OFFSETS: the eight around it, those one lower, those one higher, then straight up.
    static constexpr int kHorizontal[8][2] = {{0, -1}, {-1, 0}, {0, 1}, {1, 0}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    for (bool checkDangerous : {true, false}) {
        for (int dy : {0, -1, 1})
            for (const auto& [dx, dz] : kHorizontal)
                if (auto v = findSafeDismountLocation(level, {anchor.x + dx, anchor.y + dy, anchor.z + dz}, checkDangerous)) return v;
        if (auto v = findSafeDismountLocation(level, anchor.above(), checkDangerous)) return v;
    }
    return std::nullopt;
}

} // namespace mc::dismount
