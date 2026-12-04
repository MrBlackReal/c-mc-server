#pragma once

#include <memory>

#include "world/entity/entity.hpp"

namespace mc {

class ServerPlayer;

// Port of net.minecraft.world.entity.ExperienceOrb.
class ExperienceOrb : public Entity {
public:
    static constexpr int kLifetime = 6000;

    ExperienceOrb(int id, UUID uuid, double x, double y, double z, int value);

    // ExperienceOrb.award: `amount` split into orbs (ExperienceOrb.getExperienceValue), merged into
    // matching orbs nearby where possible.
    static void award(ServerLevel& level, double x, double y, double z, int amount);
    static int experienceValue(int maxValue);

    void tick(ServerLevel& level) override;
    double defaultGravity() const override { return 0.03; }
    BlockPos blockPosBelowThatAffectsMyMovement(ServerLevel& level) const override { return onPos(level, 0.999999f); }
    int movementEmission() const override { return 0; } // NONE
    nbt::Compound save() const override;
    static std::unique_ptr<ExperienceOrb> load(int id, const nbt::Compound& tag);

    // ExperienceOrb.playerTouch
    void playerTouch(ServerLevel& level, ServerPlayer& player);

    // ExperienceOrb.DATA_VALUE: what one orb of the stack is worth.
    int value() const { return entityData.getInt(gen::entity_data::ExperienceOrb::DATA_VALUE); }
    int age = 0;
    int health = 5;
    // ExperienceOrb.hurtServer: loses health (fire, lava, ...); gone at 0.
    bool hurt(ServerLevel& level, const DamageSource& source, float amount) override;
    int count = 1;

private:
    int soundSource() const override { return 8; } // AMBIENT
    void doWaterSplashEffect(ServerLevel&) override {}
    void followNearbyPlayer(ServerLevel& level);
    void scanForMerges(ServerLevel& level);
    int repairPlayerItems(ServerLevel& level, ServerPlayer& player, int amount);
    int followingPlayer_ = -1; // entity id
};

} // namespace mc
