// Beds: BedBlock.useWithoutItem, ServerPlayer.startSleepInBed / stopSleepInBed, the spawn point
// and (in PlayerList) ServerLevel's night skip once everyone sleeps.
#include <cmath>
#include <numbers>

#include "core/registries.hpp"
#include "generated/behaviour.hpp"
#include "generated/packet_ids.hpp"
#include "network/chat/component.hpp"
#include "server/minecraft_server.hpp"
#include "server/network/listeners.hpp"
#include "util/json.hpp"
#include "world/entity/dismount_helper.hpp"
#include "world/level/block/block_state.hpp"

namespace mc {

namespace cb = packets::play_cb;
namespace bs = blocks;

namespace {

} // namespace

// Level.isDarkOutside for the overworld: skyDarken = 15 - sky light level, bright below 4.
bool ServerGamePacketListener::isDarkOutside() {
    auto* clock = server_.clockManager().byName("minecraft:overworld");
    if (!clock) return false;
    int skyDarken = static_cast<int>(15.0f - 15.0f * ServerClockManager::skyLightMultiplier(clock->totalTicks));
    return skyDarken >= 4; // (no weather yet: rain would darken it)
}

// BedBlock.useWithoutItem
UseResult ServerGamePacketListener::useBed(BlockPos pos, BlockStateId state) {
    ServerLevel& level = player_->level();
    uint32_t block = bs::blockOf(state);
    Direction facing = direction::byName(bs::getValue(state, "facing").value_or("north"));
    bool head = bs::getValue(state, "part") == "head";
    BlockPos otherPos = pos.relative(head ? direction::opposite(facing) : facing);
    BlockStateId other = level.getBlockState(otherPos);
    if (bs::blockOf(other) != block || bs::getValue(other, "part") == bs::getValue(state, "part")) return UseResult::Consume;
    if (!head) {
        pos = otherPos;
        state = other;
    }
    // The overworld's bed rule (EnvironmentAttributes.BED_RULE): sleep when dark, always set the spawn.
    // TODO: other dimensions (beds explode in the Nether and the End).
    if (bs::getBool(state, "occupied")) {
        sendOverlay(Component::translatable("block.minecraft.bed.occupied"));
        return UseResult::SuccessServer;
    }
    if (player_->isSleeping()) return UseResult::SuccessServer; // (already sleeping: OTHER_PROBLEM)
    // ServerPlayer.startSleepInBed: close enough, room above, then the spawn point, then darkness.
    auto reachable = [&](BlockPos b) {
        return std::abs(player_->x - (b.x + 0.5)) <= 3.0 && std::abs(player_->y - b.y) <= 2.0 && std::abs(player_->z - (b.z + 0.5)) <= 3.0;
    };
    if (!reachable(pos) && !reachable(pos.relative(direction::opposite(facing)))) {
        sendOverlay(Component::translatable("block.minecraft.bed.too_far_away"));
        return UseResult::SuccessServer;
    }
    auto freeAt = [&](BlockPos b) { return !bs::isCollisionFullBlock(level.getBlockState(b)); }; // !isSuffocating
    if (!freeAt(pos.above()) || !freeAt(pos.above().relative(direction::opposite(facing)))) {
        sendOverlay(Component::translatable("block.minecraft.bed.obstructed"));
        return UseResult::SuccessServer;
    }
    ServerPlayer::RespawnConfig spawn{std::string(level.dimension()), pos, player_->yRot, player_->xRot, false};
    if (!player_->respawn || !player_->respawn->samePosition(spawn)) sendSystemMessage(Component::translatable("block.minecraft.set_spawn"));
    player_->respawn = spawn;
    if (!isDarkOutside()) {
        sendOverlay(Component::translatable("block.minecraft.bed.no_sleep"));
        return UseResult::SuccessServer;
    }
    // (monsters nearby would keep a survival player awake: there are no monsters yet)
    // LivingEntity.startSleeping: lie down on the bed.
    double sleepHeight = 0;
    for (const auto& b : gen::kShapes[gen::kStateShape[state]]) sleepHeight = std::max<double>(sleepHeight, b.maxY);
    player_->x = pos.x + 0.5, player_->y = pos.y + sleepHeight + 0.125, player_->z = pos.z + 0.5;
    level.setBlock(pos, bs::setBool(state, "occupied", true));
    player_->setPose(gen::pose::SLEEPING);
    player_->setSleepingPos(pos);
    player_->vx = player_->vy = player_->vz = 0; // (hasImpulse)
    player_->sleepCounter = 0;
    server_.playerList().updateSleepingPlayerList();
    return UseResult::SuccessServer;
}

// ServerPlayer.stopSleepInBed: out of bed, standing next to it.
void ServerGamePacketListener::stopSleepInBed(bool forcefulWakeUp, bool updateLevelList) {
    if (!player_->isSleeping()) return;
    Packet anim(cb::ANIMATE); // ClientboundAnimatePacket WAKE_UP, to everyone who sees the player and the player
    anim.writeVarInt(player_->id());
    anim.writeByte(0);
    player_->level().sendToTrackingPlayersAndSelf(*player_, anim);
    ServerLevel& level = player_->level();
    BlockPos bed = *player_->sleepingPos();
    BlockStateId state = level.getBlockState(bed);
    if (bs::isInstance(bs::blockOf(state), "BedBlock")) { // LivingEntity.stopSleeping
        Direction facing = direction::byName(bs::getValue(state, "facing").value_or("north"));
        level.setBlock(bed, bs::setBool(state, "occupied", false));
        auto standUp = dismount::bedStandUpPosition(level, bed, facing, player_->yRot);
        double sx = standUp ? standUp->x : bed.x + 0.5, sy = standUp ? standUp->y : bed.y + 1.1, sz = standUp ? standUp->z : bed.z + 0.5;
        double lx = bed.x + 0.5 - sx, lz = bed.z + 0.5 - sz;
        double len = std::sqrt(lx * lx + (bed.y - sy) * (bed.y - sy) + lz * lz);
        float yaw = static_cast<float>(std::atan2(lz / len, lx / len) * 57.2957763671875 - 90.0);
        yaw = std::fmod(yaw, 360.0f); // Mth.wrapDegrees
        if (yaw >= 180.0f) yaw -= 360.0f;
        if (yaw < -180.0f) yaw += 360.0f;
        player_->x = sx, player_->y = sy, player_->z = sz;
        player_->yRot = yaw;
        player_->xRot = 0.0f;
    }
    player_->setPose(gen::pose::STANDING);
    player_->clearSleepingPos();
    player_->sleepCounter = forcefulWakeUp ? 0 : 100; // Player.stopSleepInBed
    if (updateLevelList) server_.playerList().updateSleepingPlayerList();
    teleport(player_->x, player_->y, player_->z, player_->yRot, player_->xRot);
}

// Player.tick while sleeping: counts up, and wakes at daybreak.
void ServerGamePacketListener::tickSleeping() {
    if (player_->isSleeping()) {
        if (++player_->sleepCounter > 100) player_->sleepCounter = 100;
        if (!isDarkOutside()) stopSleepInBed(false, true);
    } else if (player_->sleepCounter > 0 && ++player_->sleepCounter >= 110) {
        player_->sleepCounter = 0;
    }
}

// Player.sendOverlayMessage: a system chat message shown above the hotbar.
void ServerGamePacketListener::sendOverlay(const Component& message) {
    Packet p(cb::SYSTEM_CHAT);
    nbt::writeNetwork(p, message.toNbt());
    p.writeBool(true); // overlay
    conn_.send(p);
}

} // namespace mc
