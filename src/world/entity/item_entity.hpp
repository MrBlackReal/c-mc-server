#pragma once

#include <optional>
#include <random>

#include "world/entity/entity.hpp"
#include "world/item/item_stack.hpp"

namespace mc {

class ServerLevel;

// Port of net.minecraft.world.entity.item.ItemEntity.
class ItemEntity : public Entity {
public:
    static constexpr int kDefaultPickupDelay = 10;
    static constexpr int kLifetime = 6000;

    ItemEntity(int id, UUID uuid, double x, double y, double z, ItemStack item);
    // ItemEntity(level, x, y, z, stack): random horizontal kick, 0.2 upwards.
    static ItemEntity* spawn(ServerLevel& level, double x, double y, double z, ItemStack item, std::mt19937& random);

    void tick(ServerLevel& level) override;
    double defaultGravity() const override { return 0.04; }
    BlockPos blockPosBelowThatAffectsMyMovement(ServerLevel& level) const override { return onPos(level, 0.999999f); }
    nbt::Compound save() const override;
    // ItemEntity.setItem: a new stack (sent to clients as DATA_ITEM). `item` itself may also be
    // changed in place, as vanilla does with getItem() (picking part of it up): that isn't sent.
    void setItem(ItemStack stack);
    void updateDataBeforeSync() override;
    static std::unique_ptr<ItemEntity> load(int id, const nbt::Compound& tag);

    bool isMergable() const;
    // ItemEntity.hurtServer: fire, lava, ... take health away; at 0 it's destroyed (and a
    // shulker box or bundle spills its contents). Items resistant to the damage aren't hurt.
    bool hurt(ServerLevel& level, const DamageSource& source, float amount) override;
    Component name() const override; // ItemEntity.getName: the stack's name
    bool fireImmune() const override; // also not hurt by minecraft:in_fire (netherite)

    ItemStack item; // the live stack (ItemEntity.getItem)
    int pickupDelay = 0;
    int age = 0;
    std::optional<UUID> thrower;
    std::optional<UUID> target; // "Owner": only this player may pick it up
    int health = 5;

private:
    void mergeWithNeighbours(ServerLevel& level);
    int soundSource() const override { return 8; } // AMBIENT
    bool shouldPlayLavaHurtSound() const override { return health <= 0 || tickCount % 10 == 0; }
};

} // namespace mc
