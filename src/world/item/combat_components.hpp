#pragma once

#include <optional>
#include <vector>

#include "server/level/server_level.hpp"
#include "world/item/item_stack.hpp"

namespace mc {

class DamageSource;
class LivingEntity;

// The item components melee and blocking read, from an item's (patched or default) value.
namespace items {

// SwingAnimation (minecraft:attack_animation / minecraft:interact_animation): the type
// (SwingAnimationType: 0 none, 1 whack, 2 stab) and length of a swing.
struct SwingAnimation {
    int type = 1;
    int duration = 6;
    bool operator==(const SwingAnimation&) const = default;
};
SwingAnimation attackAnimation(const ItemStack& stack);   // ItemStack.getAttackAnimation
SwingAnimation interactAnimation(const ItemStack& stack); // ItemStack.getInteractAnimation

// Weapon (minecraft:weapon): durability lost per hit and how long it disables a shield.
struct Weapon {
    int itemDamagePerAttack = 1;
    float disableBlockingForSeconds = 0;
};
std::optional<Weapon> weapon(const ItemStack& stack);

// AttackRange (minecraft:attack_range), or AttackRange.defaultFor (the entity interaction range).
struct AttackRange {
    float minReach = 0, maxReach = 3, minCreativeReach = 0, maxCreativeReach = 5, hitboxMargin = 0.3f, mobFactor = 1;
};
std::optional<AttackRange> attackRange(const ItemStack& stack);

// A HolderSet<DamageType> as saved: an id, "#tag" or a list of ids.
bool damageTypeSetContains(const nbt::Tag& set, const DamageSource& source);

// BlocksAttacks (minecraft:blocks_attacks): shields.
struct BlocksAttacks {
    float blockDelaySeconds = 0;
    float disableCooldownScale = 1;
    struct DamageReduction {
        float horizontalBlockingAngle = 90;
        std::optional<nbt::Tag> type; // HolderSet<DamageType>
        float base = 0, factor = 1;
        float resolve(const DamageSource& source, float dealtDamage, double angle) const;
    };
    std::vector<DamageReduction> damageReductions{DamageReduction{}};
    struct ItemDamageFunction {
        float threshold = 1, base = 0, factor = 1;
        int apply(float dealtDamage) const;
    } itemDamage;
    std::optional<nbt::Tag> bypassedBy;
    std::optional<SoundRef> blockSound, disableSound;

    static std::optional<BlocksAttacks> of(const ItemStack& stack);
    int blockDelayTicks() const;
    float resolveBlockedDamage(const DamageSource& source, float dealtDamage, double angle) const;
    // onBlocked: the block sound at the user.
    void onBlocked(ServerLevel& level, LivingEntity& user) const;
    // disable: players get a cooldown on the item; the user stops blocking (with the sound).
    void disable(ServerLevel& level, LivingEntity& user, float baseSeconds, const ItemStack& blockingWith) const;
    // hurtBlockingItem: players' shields lose durability for what they blocked.
    void hurtBlockingItem(ServerLevel& level, LivingEntity& user, int hand, float damage) const;
};

} // namespace items
} // namespace mc
