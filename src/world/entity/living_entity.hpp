#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <optional>

#include "generated/behaviour.hpp"
#include "world/damagesource/combat_tracker.hpp"
#include "world/effect/mob_effect_instance.hpp"
#include "world/entity/ai/attributes/attributes.hpp"
#include "world/entity/entity.hpp"

namespace mc {

namespace items {
struct SwingAnimation;
struct AttackRange;
}

// The six equipment slots players have (EquipmentSlot MAINHAND..HEAD).
// TODO: BODY and SADDLE with the mobs that wear them.
inline constexpr EquipmentSlot kEquipmentSlots[] = {EquipmentSlot::MainHand, EquipmentSlot::OffHand, EquipmentSlot::Feet,
                                                    EquipmentSlot::Legs,     EquipmentSlot::Chest,   EquipmentSlot::Head};

// Port of net.minecraft.world.entity.LivingEntity: health, attributes, mob effects, equipment,
// sleeping, and taking damage and dying.
//
class LivingEntity : public Entity {
public:
    // Defines LivingEntity's synched data (after Entity's); subclasses define theirs after it.
    LivingEntity(int typeId, int id, UUID uuid, double x, double y, double z);

    EntityDimensions dimensionsFor(int pose) const override; // sleeping: LivingEntity.SLEEPING_DIMENSIONS
    bool isAlive() const override { return !removed && health() > 0.0f; }
    bool usesSteppedInterpolation() const override { return true; }
    float yHeadRot() const override { return yHeadRot_; }
    void setYHeadRot(float rot) { yHeadRot_ = rot; }
    void updateDataBeforeSync() override; // updateDirtyEffects

    // LivingEntity.hurtServer: the whole damage pipeline (cooldown, armor, resistance and
    // enchantments, absorption), knockback, sounds and death.
    bool hurt(ServerLevel& level, const DamageSource& source, float amount) override;
    virtual bool isInvulnerableTo(ServerLevel& level, const DamageSource& source) const;
    void heal(float amount);
    virtual void die(ServerLevel& level, const DamageSource& source);
    void knockback(ServerLevel& level, double power, double xd, double zd);
    bool causeFallDamage(ServerLevel& level, double fallDistance, float damageModifier, const DamageSource& source) override;
    void checkFallDamage(ServerLevel& level, double ya, bool onGround, BlockStateId onState, BlockPos pos) override;
    // The current impulse context (a mace smash; wind charges): a fall that follows it hurts only
    // for the part below where it struck, and the context outlives landings for a grace time.
    std::optional<Vec3> currentImpulseImpactPos;
    void setIgnoreFallDamageFromCurrentImpulse(bool ignore, Vec3 impactPos) {
        if (ignore) applyPostImpulseGraceTime(40), currentImpulseImpactPos = impactPos;
        else impulseGraceTime_ = 0;
    }
    void applyPostImpulseGraceTime(int ticks) { impulseGraceTime_ = std::max(impulseGraceTime_, ticks); }
    bool isIgnoringFallDamageFromCurrentImpulse() const { return currentImpulseImpactPos.has_value(); }
    bool isInPostImpulseGraceTime() const { return impulseGraceTime_ > 0; }
    void tryResetCurrentImpulseContext() {
        if (impulseGraceTime_ == 0) resetCurrentImpulseContext();
    }
    void resetCurrentImpulseContext() { impulseGraceTime_ = 0, currentImpulseImpactPos.reset(); }
    // LivingEntity.getKillCredit: the player that hurt it last, else the mob.
    LivingEntity* getKillCredit(ServerLevel& level) const;
    void setLastHurtByPlayer(const UUID& player, int timeToRemember) {
        lastHurtByPlayer_ = player;
        lastHurtByPlayerMemoryTime_ = timeToRemember;
    }
    void setLastHurtByMob(const LivingEntity* mob) {
        lastHurtByMob_ = mob ? mob->id() : -1;
        lastHurtByMobTimestamp_ = tickCount;
    }
    CombatTracker& combatTracker() { return combatTracker_; }
    virtual void onEnterCombat() {}
    virtual void onLeaveCombat() {}
    // LivingEntity.onClimbable (remembers the climbable for fall death messages).
    virtual bool onClimbable(ServerLevel& level);
    const std::optional<BlockPos>& lastClimbablePos() const { return lastClimbablePos_; }
    int armorValue() const { return static_cast<int>(std::floor(attributeValue(gen::attribute::ARMOR))); }
    // LivingEntity.stopSleeping: off the bed (it's free again), standing next to it.
    void stopSleeping(ServerLevel& level);
    struct FallSounds {
        std::string_view small, big;
    };
    virtual FallSounds fallSounds() const { return {"minecraft:entity.generic.small_fall", "minecraft:entity.generic.big_fall"}; }
    int damageCooldownTime = 0; // (invulnerableTime): 20 after a hit, extra damage only above lastHurt
    float lastHurt = 0;
    int noActionTime = 0;

    // Health (DATA_HEALTH_ID) and absorption.
    float health() const { return entityData.getFloat(gen::entity_data::LivingEntity::DATA_HEALTH_ID); }
    void setHealth(float health);
    float maxHealth() const { return static_cast<float>(attributeValue(gen::attribute::MAX_HEALTH)); }
    bool isDeadOrDying() const { return health() <= 0.0f; }
    virtual float absorptionAmount() const { return absorptionAmount_; }
    void setAbsorptionAmount(float amount);
    float maxAbsorption() const { return static_cast<float>(attributeValue(gen::attribute::MAX_ABSORPTION)); }

    // Attributes (LivingEntity.getAttribute / getAttributeValue).
    AttributeMap& attributes() { return attributes_; }
    const AttributeMap& attributes() const { return attributes_; }
    AttributeInstance* attribute(int attribute) { return attributes_.instance(attribute); }
    double attributeValue(int attribute) const { return attributes_.value(attribute); }

    // Mob effects (LivingEntity.activeEffects).
    const std::map<int, MobEffectInstance>& activeEffects() const { return activeEffects_; }
    bool hasEffect(int effect) const { return activeEffects_.contains(effect); }
    const MobEffectInstance* effect(int effect) const {
        auto it = activeEffects_.find(effect);
        return it == activeEffects_.end() ? nullptr : &it->second;
    }
    // addEffect: a new effect, or MobEffectInstance.update on the one it has. True if it changed.
    bool addEffect(MobEffectInstance effect, const Entity* source = nullptr);
    // LivingEntity.canBeAffected: the entity types immune to infested, oozing, poison and regeneration.
    bool canBeAffected(const MobEffectInstance& effect) const;
    // forceAddEffect: replaces whatever it has.
    void forceAddEffect(MobEffectInstance effect, const Entity* source = nullptr);
    bool removeEffect(int effect);
    bool removeAllEffects();

    // ItemStack.hurtAndBreak(amount, entity, slot): wears an item down (Unbreaking), breaking it
    // with the slot's break event.
    void hurtAndBreak(ServerLevel& level, ItemStack& stack, int amount, EquipmentSlot slot);
    virtual bool hasInfiniteMaterials() const { return false; }

    // LivingEntity.swing: a swing (ClientboundSwingAnimationPacket to the trackers, and the
    // swinging player if `sendToSwingingEntity`) unless the last one is in its first half.
    bool swing(ServerLevel& level, int hand, const items::SwingAnimation& animation, bool sendToSwingingEntity);
    // swingAndResetAttackStrength: players' attack strength restarts with a swing that happened.
    virtual void swingAndResetAttackStrength(ServerLevel& level, int hand, const items::SwingAnimation& animation, bool sendToSwingingEntity) {
        swing(level, hand, animation, sendToSwingingEntity);
    }

    // Blocking with an item that has minecraft:blocks_attacks (shields).
    // getItemBlockingWith: the item in use, once its block delay is over.
    const ItemStack* itemBlockingWith() const;
    bool isBlocking() const { return itemBlockingWith() != nullptr; }
    // applyItemBlocking: how much of `damage` the blocking item takes (facing the source), wearing
    // it down; a living direct attacker of a melee hit is pushed back (blockUsingItem).
    float applyItemBlocking(ServerLevel& level, const DamageSource& source, float damage);
    // getSecondsToDisableBlocking: the weapon's disable_blocking_for_seconds, when it's the item
    // in use (or in hand).
    float secondsToDisableBlocking();
    // The item attacks are made with (getWeaponItem).
    virtual ItemStack& weaponItem() { return mainHandItem(); }
    // getActiveItem: the item being used, else the main hand.
    ItemStack& activeItem() { return isUsingItem() ? itemInHand(usedItemHand()) : mainHandItem(); }
    // setLastHurtMob: the living entity it last attacked, and when.
    void setLastHurtMob(const Entity& target);
    int lastHurtMob() const { return lastHurtMob_; }

    // LivingEntity.onEquipItem (from setItemSlot and the armor and offhand slots): a different
    // item put on where its equippable component goes makes its equip sound.
    void onEquipItem(ServerLevel& level, EquipmentSlot slot, const ItemStack& oldStack, const ItemStack& stack);
    // setItemSlot: replaces what's in the slot (onEquipItem).
    void setItemSlot(ServerLevel& level, EquipmentSlot slot, ItemStack stack);

    // Equipment: the item in a slot (ServerPlayer: its inventory).
    virtual ItemStack& itemBySlot(EquipmentSlot slot) { return equipment_[static_cast<int>(slot)]; }
    ItemStack& mainHandItem() { return itemBySlot(EquipmentSlot::MainHand); }
    ItemStack& offhandItem() { return itemBySlot(EquipmentSlot::OffHand); }
    // ServerEntity pairing: what a player who starts seeing this entity is told it wears.
    std::vector<std::pair<EquipmentSlot, ItemStack>> visibleEquipment();

    // Using an item over time (eating, drinking; shields and spears later): the item, the ticks
    // left, and DATA_LIVING_ENTITY_FLAGS bit 1 (using) and bit 2 (with the offhand).
    bool isUsingItem() const;
    int usedItemHand() const; // 0 main hand, 1 offhand
    ItemStack& itemInHand(int hand) { return itemBySlot(hand == 1 ? EquipmentSlot::OffHand : EquipmentSlot::MainHand); }
    const ItemStack& useItem() const { return useItem_; }
    int useItemRemainingTicks() const { return useItemRemaining_; }
    void startUsingItem(ServerLevel& level, int hand);
    // releaseUsingItem: the client let go of the use button (Item.releaseUsing: bows, tridents, ...).
    void releaseUsingItem(ServerLevel& level);
    void stopUsingItem();

    // Spears (see world/item/spear.hpp). stabAttack: a hit with the weapon in `slot`, dealing damage,
    // knockback and dismounting as asked; true if anything came of it (TODO (5): mobs').
    virtual bool stabAttack(ServerLevel& /*level*/, EquipmentSlot /*slot*/, Entity& /*target*/, float /*damage*/, bool /*dealsDamage*/,
                            bool /*dealsKnockback*/, bool /*dismounts*/) {
        return false;
    }
    virtual void onAttack() {}
    // postPiercingAttack: the weapon's post_piercing_attack enchantment effects (Lunge)
    void postPiercingAttack(ServerLevel& level);
    // getAttackRangeWith: the weapon's attack_range, else AttackRange.defaultFor
    items::AttackRange attackRangeWith(const ItemStack& weapon) const;
    // A kinetic weapon's use remembers whom it hit, and when (recentKineticEnemies, by entity id).
    bool wasRecentlyStabbed(ServerLevel& level, const Entity& target, int allowedTime) const;
    void rememberStabbedEntity(ServerLevel& level, const Entity& target);
    // What a use left over beyond the stack (a bowl from a stack of stews): players keep it.
    virtual void handleExtraItemsCreatedOnUse(const ItemStack& /*extra*/) {}
    // LivingEntity.randomTeleport: down from (x, y, z) to the first block entities can stand on;
    // there if the box is free of blocks, liquids and blocks `invalid` accepts (event 46 with
    // particles). TODO: the world border (clampVec3ToBound), riding.
    bool randomTeleport(ServerLevel& level, double x, double y, double z, bool showParticles, const std::function<bool(BlockStateId)>& invalid);

    // Entity.remove(KILLED) for a living entity: it leaves the level.
    virtual void removeFromLevel(ServerLevel& /*level*/) { removed = true; }
    // LivingEntity.triggerOnDeathMobEffects, before a removal as KILLED: each effect's
    // onMobRemoved, then the effects are gone (without telling anyone).
    void triggerOnDeathMobEffects(ServerLevel& level);

    // Sleeping (SLEEPING_POS_ID).
    std::optional<BlockPos> sleepingPos() const;
    bool isSleeping() const { return sleepingPos().has_value(); }
    void setSleepingPos(BlockPos pos);
    void clearSleepingPos();

    // ItemStack.forEachModifier: the item's attribute modifiers for `slot` (component or the item's
    // defaults) and its enchantments' attribute effects.
    static void forEachItemModifier(const ItemStack& stack, EquipmentSlot slot, const std::function<void(int, attributes::Modifier)>& f);

protected:
    // completeUsingItem: the use time is up; ItemStack.finishUsingItem gives the item's result.
    virtual void completeUsingItem(ServerLevel& level);
    void updatingUsingItem(ServerLevel& level);
    void setLivingEntityFlag(int flag, bool value);

    // LivingEntity.tick: Entity.tick (baseTick), equipment changes, then aiStep.
    void livingTick(ServerLevel& level);
    // LivingEntity.baseTick (the parts ported so far).
    void livingBaseTick(ServerLevel& level);
    // LivingEntity.aiStep: tiny velocities dropped, travel, the blocks moved through, frost.
    virtual void aiStep(ServerLevel& level);

    // ---- movement (living_entity_travel.cpp)
public:
    float maxUpStep() const override { return static_cast<float>(attributeValue(gen::attribute::STEP_HEIGHT)); }
    double defaultGravity() const override { return attributeValue(gen::attribute::GRAVITY); }
    double effectiveGravity() const override; // slow falling caps it at 0.01 while falling
    float airDrag() const override;
    float speed = 0; // LivingEntity.speed: set from the movement speed attribute
    bool jumping = false;
    float xxa = 0, yya = 0, zza = 0; // the AI's (a rider's) input
    // Entity.movementThisTick, for a move the server accepted from outside travel (a player's
    // packets): block effects (pressure plates, cactus, fire) apply along it in the next aiStep.
    void recordMovement(Vec3 from) {
        if (!movementStart_) movementStart_ = from;
    }
    // Entity.moveRelative / getInputVector
    void moveRelative(float speed, Vec3 input);
protected:
    double entityBounciness() const override { return attributeValue(gen::attribute::BOUNCINESS); }
    float blockSpeedFactor(ServerLevel& level) const override;
    // LivingEntity.travel: in a fluid, gliding, or in the air.
    virtual void travel(ServerLevel& level, Vec3 input);
    void travelInAir(ServerLevel& level, Vec3 input);
    void travelInFluid(ServerLevel& level, Vec3 input);
    void travelFallFlying(ServerLevel& level, Vec3 input);
    virtual bool isAffectedByFluids() const { return true; }
    virtual float waterSlowDown() const { return 0.8f; } // getWaterSlowDown
    virtual float flyingSpeed() const { return 0.02f; }  // getFlyingSpeed
    double fluidJumpThreshold() const { return eyeHeight() < 0.4 ? 0.0 : 0.4; }
    // Entity.isFree: no block collision and no liquid in the box moved by (dx, dy, dz)
    bool isFree(ServerLevel& level, double dx, double dy, double dz);
    std::optional<Vec3> movementStart_;
    void onBelowWorld(ServerLevel& level) override;
    int decreaseAirSupply(ServerLevel& level, int supply);
    bool isInWall(ServerLevel& level) const;
    static constexpr int kMaxAirSupply = 300; // getMaxAirSupply
    virtual void internalSetAbsorptionAmount(float amount) { absorptionAmount_ = amount; }

    virtual void onEffectAdded(const MobEffectInstance& effect, const Entity* source);
    virtual void onEffectUpdated(const MobEffectInstance& effect, bool doRefreshAttributes, const Entity* source);
    virtual void onEffectsRemoved(const std::vector<MobEffectInstance>& effects);
    void tickEffects(ServerLevel& level);
    // LivingEntity.detectEquipmentUpdates: modifiers of changed items, set_equipment to trackers.
    void detectEquipmentUpdates(ServerLevel& level);

    virtual void actuallyHurt(ServerLevel& level, const DamageSource& source, float amount);
    float damageAfterArmorAbsorb(ServerLevel& level, const DamageSource& source, float amount);
    float damageAfterMagicAbsorb(ServerLevel& level, const DamageSource& source, float amount);
    virtual void hurtArmor(ServerLevel& /*level*/, const DamageSource& /*source*/, float /*amount*/) {}
    virtual void hurtHelmet(ServerLevel& /*level*/, const DamageSource& /*source*/, float /*amount*/) {}
    // LivingEntity.doHurtEquipment: wearing down armor that's damaged on hurt.
    void doHurtEquipment(ServerLevel& level, const DamageSource& source, float amount, std::initializer_list<EquipmentSlot> slots);
    virtual std::string_view hurtSound(const DamageSource& /*source*/) const { return "minecraft:entity.generic.hurt"; }
    virtual std::string_view deathSound() const { return "minecraft:entity.generic.death"; }
    void makeSound(ServerLevel& level, std::string_view sound);
    float voicePitch(ServerLevel& level) const;
    void playSecondaryHurtSound(ServerLevel& level, const DamageSource& source);
    void dealDefaultKnockback(ServerLevel& level, const DamageSource& source, float damage, bool blocked);
    bool checkTotemDeathProtection(ServerLevel& level, const DamageSource& source);
    // LivingEntity.tickDeath: removed 20 ticks after dying.
    void tickDeath(ServerLevel& level);
    virtual void dropAllDeathLoot(ServerLevel& level, const DamageSource& source);
    virtual void dropEquipment(ServerLevel& /*level*/) {}
    void dropExperience(ServerLevel& level, Entity* killer);
    virtual int baseExperienceReward(ServerLevel& /*level*/) const { return 0; }
    virtual bool isAlwaysExperienceDropper() const { return false; }
    virtual void indicateDamage(double /*xd*/, double /*zd*/) {}
    // blockUsingItem: `attacker`'s hit was blocked; blockedByItem: the attacker's side of it.
    virtual void blockUsingItem(ServerLevel& level, LivingEntity& attacker, const DamageSource& source, float damage, bool fullyBlocked);
    virtual void blockedByItem(ServerLevel& level, LivingEntity& defender, const DamageSource& source, float damage, bool fullyBlocked);
    int modifiedSwingDuration(const items::SwingAnimation& animation) const;
    void broadcastDamageEvent(ServerLevel& level, const DamageSource& source);

    bool dead_ = false;

    // LivingEntity's own saved fields (addAdditionalSaveData / readAdditionalSaveData).
    void saveLiving(nbt::Compound& tag) const;
    void loadLiving(const nbt::Compound& tag);

    float yHeadRot_ = 0;
    float yBodyRot = 0;
    int hurtTime = 0;
    int hurtDuration = 0;
    int deathTime = 0;
    int64_t lastDamageStamp = 0;

private:
    int impulseGraceTime_ = 0; // currentImpulseContextResetGraceTime
    std::optional<std::map<int, int64_t>> recentKineticEnemies_;
    void removeFrost();
    void tryAddFrost(ServerLevel& level);
public:
    bool canFreeze() const override;
protected:
    void refreshDirtyAttributes();
    void onAttributeUpdated(int attribute);
    void updateInvisibilityStatus();
    void updateSynchronizedMobEffectParticles();
    void addEffectModifiers(const MobEffectInstance& effect);
    void removeEffectModifiers(int effect);

    AttributeMap attributes_;
    CombatTracker combatTracker_{*this};
    std::optional<UUID> lastHurtByPlayer_;
    int lastHurtByPlayerMemoryTime_ = 0;
    int lastHurtByMob_ = -1; // entity id
    int lastHurtByMobTimestamp_ = 0;
    int lastHurtMob_ = -1; // entity id
    int lastHurtMobTimestamp_ = 0;
    // LivingEntity.SwingState (what the server needs of it: the swing and its age).
    struct Swing {
        int hand, type, duration, durationTicks;
    };
    std::optional<Swing> currentSwing_;
    int swingTicks_ = 0;
    std::optional<BlockPos> lastClimbablePos_;
    std::map<int, MobEffectInstance> activeEffects_;
    bool effectsDirty_ = true;
    int effectsVersion_ = 0;
    ItemStack useItem_;
    int useItemRemaining_ = 0; // changes whenever an effect is added or removed (tickEffects checks it)
    float absorptionAmount_ = 0;
    std::array<ItemStack, 6> equipment_{};
    std::array<ItemStack, 6> lastEquipmentItems_{};
};

} // namespace mc
