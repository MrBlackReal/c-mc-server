// Melee: Player.attack and the parts of Player / ServerPlayer it uses.
#include <algorithm>
#include <cmath>

#include "core/registries.hpp"
#include "generated/packet_ids.hpp"
#include "network/connection.hpp"
#include "server/level/server_player.hpp"
#include "util/mth.hpp"
#include "world/item/combat_components.hpp"
#include "world/item/enchantment/enchantment_helper.hpp"
#include "world/item/item_logic.hpp"

namespace mc {

namespace {
constexpr float kDegToRad = static_cast<float>(3.141592653589793 / 180.0); // (float) (Math.PI / 180.0)

// ClientboundAnimatePacket (CRITICAL_HIT 1, MAGIC_CRITICAL_HIT 2) about `target`.
Packet animate(const Entity& target, int action) {
    Packet p(packets::play_cb::ANIMATE);
    p.writeVarInt(target.id());
    p.writeByte(static_cast<uint8_t>(action));
    return p;
}
} // namespace

float ServerPlayer::currentItemAttackStrengthDelay() const {
    return static_cast<float>(1.0 / attributeValue(gen::attribute::ATTACK_SPEED) * 20.0);
}

float ServerPlayer::attackStrengthScale(float a) const {
    return std::clamp((attackStrengthTicker + a) / currentItemAttackStrengthDelay(), 0.0f, 1.0f);
}

bool ServerPlayer::cannotAttackWithItem(const ItemStack& stack, int tolerance) const {
    auto charge = items::effectiveComponent(stack, "minecraft:minimum_attack_charge");
    float required = charge && charge->isNumeric() ? static_cast<float>(charge->asDouble()) : 0.0f;
    float optimistic = (attackStrengthTicker + tolerance) / currentItemAttackStrengthDelay();
    return required > 0.0f && optimistic < required;
}

void ServerPlayer::swingAndResetAttackStrength(ServerLevel& lvl, int hand, const items::SwingAnimation& animation, bool sendToSwingingEntity) {
    if (swing(lvl, hand, animation, sendToSwingingEntity)) resetAttackStrengthTicker();
}

bool ServerPlayer::isWithinAttackRange(const ItemStack& weapon, const AABB& box, double buffer) const {
    // AttackRange.isInRange (defaultFor: the entity interaction range, no margin)
    std::optional<items::AttackRange> range = attackRangeWith(weapon);
    bool creative = gameMode == GameType::Creative;
    double distance = std::sqrt(box.distanceToSqr(x, eyeY(), z));
    double minReach = (creative ? range->minCreativeReach : range->minReach) - range->hitboxMargin - buffer;
    double maxReach = (creative ? range->maxCreativeReach : range->maxReach) + range->hitboxMargin + buffer;
    return distance >= minReach && distance <= maxReach;
}

bool ServerPlayer::isWithinEntityInteractionRange(const AABB& box, double buffer) const {
    double maxRange = attributeValue(gen::attribute::ENTITY_INTERACTION_RANGE) + buffer;
    return box.distanceToSqr(x, eyeY(), z) < maxRange * maxRange;
}

void ServerPlayer::blockUsingItem(ServerLevel& lvl, LivingEntity& attacker, const DamageSource& source, float damage, bool fullyBlocked) {
    LivingEntity::blockUsingItem(lvl, attacker, source, damage, fullyBlocked);
    const ItemStack* blockingWith = itemBlockingWith();
    auto blocks = blockingWith ? items::BlocksAttacks::of(*blockingWith) : std::nullopt;
    float seconds = attacker.secondsToDisableBlocking();
    if (seconds > 0.0f && blocks) blocks->disable(lvl, *this, seconds, ItemStack(*blockingWith));
}

namespace {
bool isMace(const ItemStack& stack) { return !stack.isEmpty() && stack.info().itemClass == "MaceItem"; }

// MaceItem.canSmashAttack
bool canSmashAttack(const LivingEntity& attacker) { return attacker.fallDistance > 1.5 && !attacker.isFallFlying(); }

// MaceItem.getAttackDamageBonus: by how far the attacker fell, and Density's bit per block.
float maceDamageBonus(ServerLevel& level, LivingEntity& attacker, Entity& victim, const DamageSource& source) {
    if (!canSmashAttack(attacker)) return 0.0f;
    double fallDistance = attacker.fallDistance, damage;
    if (fallDistance <= 3.0) damage = 4.0 * fallDistance;
    else if (fallDistance <= 8.0) damage = 12.0 + 2.0 * (fallDistance - 3.0);
    else damage = 22.0 + fallDistance - 8.0;
    return static_cast<float>(damage + enchantments::modifyFallBasedDamage(level, attacker.weaponItem(), victim, source, 0.0f) * fallDistance);
}

// MaceItem.knockback: everyone around the one smashed is thrown away from it.
void maceKnockback(ServerLevel& level, LivingEntity& attacker, LivingEntity& smashed) {
    level.levelEvent(2013, smashed.onPos(level, 0.2f), 750);
    std::vector<LivingEntity*> nearby; // getEntitiesOfClass(LivingEntity, inflate(3.5), knockbackPredicate)
    AABB area = smashed.boundingBox().inflate(3.5, 3.5, 3.5);
    for (Entity* e : level.entitiesIn<Entity>(area))
        if (auto* living = dynamic_cast<LivingEntity*>(e)) nearby.push_back(living);
    for (ServerPlayer* p : level.players())
        if (!p->removed && p->boundingBox().intersects(area)) nearby.push_back(p);
    for (LivingEntity* e : nearby) {
        // (TODO: teams' isAlliedTo, tamed animals of the attacker, marker armor stands)
        auto* player = dynamic_cast<ServerPlayer*>(e);
        if ((player && player->isSpectator()) || e == &attacker || e == &smashed || e->removed) continue;
        if (player && player->gameMode == GameType::Creative && player->flying) continue;
        Vec3 direction{e->x - smashed.x, e->y - smashed.y, e->z - smashed.z};
        if (direction.lengthSqr() > 3.5 * 3.5) continue;
        double power = (3.5 - direction.length()) * 0.7f * (attacker.fallDistance > 5.0 ? 2 : 1) *
                       (1.0 - e->attributeValue(gen::attribute::KNOCKBACK_RESISTANCE));
        if (power <= 0.0) continue;
        Vec3 push = direction.normalize().scale(power);
        e->vx += push.x, e->vy += 0.7f, e->vz += push.z; // Entity.push
        e->needsSync = true;
        if (player) player->sendMotion();
    }
}
} // namespace

void ServerPlayer::sendMotion() {
    Packet p(packets::play_cb::SET_ENTITY_MOTION);
    p.writeVarInt(id());
    p.writeLpVec3(vx, vy, vz);
    connection().send(p);
}

DamageSource ServerPlayer::createAttackSource(const ItemStack& weapon) {
    // ItemStack.getDamageSource: the damage_type component, else the item's (the mace's smash),
    // else the player's attack
    if (auto type = items::effectiveComponent(weapon, "minecraft:damage_type"); type && type->asString())
        return DamageSource(damageTypeId(*type->asString()), this, this);
    if (isMace(weapon) && canSmashAttack(*this)) return DamageSource::by("minecraft:mace_smash", this);
    return DamageSource::by("minecraft:player_attack", this);
}

void ServerPlayer::playServerSideSound(std::string_view sound) {
    level().playSound(-1, x, y, z, registries::id("minecraft:sound_event", sound).value_or(-1), soundSource(), 1.0f, 1.0f);
}

bool ServerPlayer::canCriticalAttack(const Entity& target) {
    // (not riding: no vehicles yet)
    return fallDistance > 0.0 && !onGround && !onClimbable(level()) && !isInWater() && !hasEffect(gen::mob_effect::BLINDNESS) &&
           dynamic_cast<const LivingEntity*>(&target) && !isSprinting();
}

bool ServerPlayer::isSweepAttack(bool fullStrength, bool critical, bool knockback) {
    if (!fullStrength || critical || knockback || !onGround) return false;
    double speedSq = knownMovement.x * knownMovement.x + knownMovement.z * knownMovement.z; // horizontalDistanceSqr
    double maxSpeed = speed * 2.5;
    return speedSq < maxSpeed * maxSpeed && items::hasTag(mainHandItem().item, "minecraft:swords");
}

void ServerPlayer::causeExtraKnockback(Entity& target, float knockback, Vec3 oldMovement) {
    if (knockback > 0.0f) {
        float sin = mth::sin(yRot * kDegToRad), cos = mth::cos(yRot * kDegToRad);
        if (auto* living = dynamic_cast<LivingEntity*>(&target)) {
            living->knockback(level(), knockback, sin, -cos);
        } else { // Entity.push
            target.vx += -sin * knockback, target.vy += 0.1, target.vz += cos * knockback;
            target.needsSync = true;
        }
        vx *= 0.6, vz *= 0.6;
        setSprinting(false);
    }
    // A player is told its new motion at once; everyone else sees what it was.
    if (auto* player = dynamic_cast<ServerPlayer*>(&target); player && target.syncVelocity) {
        player->sendMotion();
        target.syncVelocity = false;
        target.vx = oldMovement.x, target.vy = oldMovement.y, target.vz = oldMovement.z;
    }
}

void ServerPlayer::doSweepAttack(Entity& target, float baseDamage, const DamageSource& source, float scale) {
    ServerLevel& lvl = level();
    playServerSideSound("minecraft:entity.player.attack.sweep");
    float sweepDamage = 1.0f + static_cast<float>(attributeValue(gen::attribute::SWEEPING_DAMAGE_RATIO)) * baseDamage;
    AABB area = target.boundingBox().inflate(1.0, 0.25, 1.0);
    std::vector<LivingEntity*> nearby; // getEntitiesOfClass(LivingEntity)
    for (Entity* e : lvl.entitiesIn<Entity>(area))
        if (auto* living = dynamic_cast<LivingEntity*>(e)) nearby.push_back(living);
    for (ServerPlayer* p : lvl.players())
        if (!p->removed && p->boundingBox().intersects(area)) nearby.push_back(p);
    float sin = mth::sin(yRot * kDegToRad), cos = mth::cos(yRot * kDegToRad);
    for (LivingEntity* e : nearby) {
        // (no teams or armor stands yet: isAlliedTo, markers)
        if (e == this || e == &target || e->removed) continue;
        double dx = e->x - x, dy = e->y - y, dz = e->z - z;
        if (dx * dx + dy * dy + dz * dz >= 9.0) continue;
        float damage = enchantments::modifyDamage(lvl, weaponItem(), *e, source, sweepDamage) * scale;
        if (e->hurt(lvl, source, damage)) {
            e->knockback(lvl, 0.4f, sin, -cos);
            enchantments::doPostAttackEffects(lvl, *e, source);
        }
    }
    double px = -sin, pz = cos;
    lvl.sendParticles("minecraft:sweep_attack", x + px, y + height() * 0.5, z + pz, 0, static_cast<float>(px), 0.0f, static_cast<float>(pz), 0.0f);
}

void ServerPlayer::itemAttackInteraction(Entity& target, ItemStack& weapon, const DamageSource& source, bool applyToTarget) {
    ServerLevel& lvl = level();
    auto* living = dynamic_cast<LivingEntity*>(&target);
    bool itemHurtEnemy = false;
    if (living) { // ItemStack.hurtEnemy: Item.hurtEnemy, and weapons count as used (TODO: the stat)
        if (isMace(weapon) && canSmashAttack(*this)) { // MaceItem.hurtEnemy
            vy = 0.01f;
            // calculateImpactPosition: where an earlier impulse struck, if that's no higher
            Vec3 impact = isIgnoringFallDamageFromCurrentImpulse() && currentImpulseImpactPos->y <= y ? *currentImpulseImpactPos : Vec3{x, y, z};
            setIgnoreFallDamageFromCurrentImpulse(true, impact);
            sendMotion();
            std::string_view sound = "minecraft:item.mace.smash_air";
            if (living->onGround) {
                spawnExtraParticlesOnFall = true;
                sound = fallDistance > 5.0 ? "minecraft:item.mace.smash_ground_heavy" : "minecraft:item.mace.smash_ground";
            }
            lvl.playSound(-1, x, y, z, registries::id("minecraft:sound_event", sound).value_or(-1), soundSource(), 1.0f, 1.0f);
            maceKnockback(lvl, *this, *living);
        }
        itemHurtEnemy = items::weapon(weapon).has_value();
    }
    if (applyToTarget) enchantments::doPostAttackEffectsWithItemSource(lvl, target, source, &weapon);
    if (!weapon.isEmpty() && living && itemHurtEnemy) { // ItemStack.postHurtEnemy
        if (isMace(weapon) && canSmashAttack(*this)) resetFallDistance(); // MaceItem.postHurtEnemy
        hurtAndBreak(lvl, weapon, items::weapon(weapon)->itemDamagePerAttack, EquipmentSlot::MainHand);
    }
    // (a weapon that broke is left empty in the hand: hurtAndBreak changed it in place)
}

void ServerPlayer::attack(Entity& target) {
    ServerLevel& lvl = level();
    // cannotAttack: !isAttackable or skipAttackInteraction (TODO: entities that refuse, with mobs)
    float baseDamage = static_cast<float>(attributeValue(gen::attribute::ATTACK_DAMAGE)); // (TODO: riptide's autoSpinAttackDmg)
    ItemStack& weapon = weaponItem();
    DamageSource source = createAttackSource(weapon);
    float scale = attackStrengthScale(0.5f);
    float magicBoost = scale * (enchantments::modifyDamage(lvl, weapon, target, source, baseDamage) - baseDamage);
    baseDamage *= baseDamageScaleFactor();
    attackStrengthTicker = 0;                  // onAttack: resetOnlyAttackStrengthTicker
    // TODO (6): deflectProjectile (redirectable projectiles)
    if (baseDamage > 0.0f || magicBoost > 0.0f) {
        bool fullStrength = scale > 0.9f;
        bool knockbackAttack = false;
        if (isSprinting() && fullStrength) {
            playServerSideSound("minecraft:entity.player.attack.knockback");
            knockbackAttack = true;
        }
        if (isMace(weapon)) baseDamage += maceDamageBonus(lvl, *this, target, source); // Item.getAttackDamageBonus
        bool critical = fullStrength && canCriticalAttack(target);
        if (critical) baseDamage *= 1.5f;
        float totalDamage = baseDamage + magicBoost;
        bool sweep = isSweepAttack(fullStrength, critical, knockbackAttack);
        auto* living = dynamic_cast<LivingEntity*>(&target);
        float oldHealth = living ? living->health() : 0.0f;
        Vec3 oldMovement = target.deltaMovement();
        if (target.hurt(lvl, source, totalDamage)) { // hurtOrSimulate
            // getKnockback: the attribute and Knockback, halved
            float knockback = enchantments::modifyKnockback(lvl, weaponItem(), target, source,
                                                            static_cast<float>(attributeValue(gen::attribute::ATTACK_KNOCKBACK))) / 2.0f;
            causeExtraKnockback(target, knockback + (knockbackAttack ? 0.5f : 0.0f), oldMovement);
            if (sweep) doSweepAttack(target, baseDamage, source, scale);
            // attackVisualEffects
            if (critical) {
                playServerSideSound("minecraft:entity.player.attack.crit");
                lvl.sendToTrackingPlayersAndSelf(*this, animate(target, 1));
            }
            if (!critical && !sweep)
                playServerSideSound(fullStrength ? "minecraft:entity.player.attack.strong" : "minecraft:entity.player.attack.weak");
            if (magicBoost > 0.0f) lvl.sendToTrackingPlayersAndSelf(*this, animate(target, 2));
            setLastHurtMob(target);
            itemAttackInteraction(target, weaponItem(), source, true);
            damageStatsAndHearts(target, oldHealth);
            causeFoodExhaustion(0.1f);
        } else {
            playServerSideSound("minecraft:entity.player.attack.nodamage");
        }
    }
    postPiercingAttack(lvl);
}

void ServerPlayer::damageStatsAndHearts(Entity& target, float oldHealth) {
    auto* living = dynamic_cast<LivingEntity*>(&target);
    if (!living) return;
    float actualDamage = oldHealth - living->health(); // (TODO: Stats.DAMAGE_DEALT)
    if (actualDamage > 2.0f)
        level().sendParticles("minecraft:damage_indicator", target.x, target.y + target.height() * 0.5, target.z, static_cast<int>(actualDamage * 0.5), 0.1f,
                              0.0f, 0.1f, 0.2f);
}

bool ServerPlayer::stabAttack(ServerLevel& lvl, EquipmentSlot slot, Entity& target, float baseDamage, bool dealsDamage, bool dealsKnockback,
                              bool /*dismounts*/) {
    // (cannotAttack: TODO entities that refuse, with mobs)
    ItemStack& weapon = itemBySlot(slot);
    DamageSource source = createAttackSource(weapon);
    float magicBoost = enchantments::modifyDamage(lvl, weaponItem(), target, source, baseDamage) - baseDamage; // getEnchantedDamage
    EquipmentSlot usedSlot = usedItemHand() == 1 ? EquipmentSlot::OffHand : EquipmentSlot::MainHand;
    if (!isUsingItem() || usedSlot != slot) { // a jab, not a charge: by the attack strength
        magicBoost *= attackStrengthScale(0.5f);
        baseDamage *= baseDamageScaleFactor();
    }
    // TODO (6): dealsKnockback && deflectProjectile
    float totalDamage = dealsDamage ? baseDamage + magicBoost : 0.0f;
    auto* living = dynamic_cast<LivingEntity*>(&target);
    float oldHealth = living ? living->health() : 0.0f;
    Vec3 oldMovement = target.deltaMovement();
    bool wasHurt = dealsDamage && target.hurt(lvl, source, totalDamage); // hurtOrSimulate
    if (dealsKnockback) {
        causeExtraKnockback(target, 0.4f, oldMovement);
        float knockback = enchantments::modifyKnockback(lvl, weaponItem(), target, source, static_cast<float>(attributeValue(gen::attribute::ATTACK_KNOCKBACK))) / 2.0f;
        causeExtraKnockback(target, knockback, oldMovement);
    }
    // (dismounts: no vehicles yet)
    if (!wasHurt && !dealsKnockback) return false;
    if (magicBoost > 0.0f) lvl.sendToTrackingPlayersAndSelf(*this, animate(target, 2)); // attackVisualEffects (a stab: no sound)
    setLastHurtMob(target);
    itemAttackInteraction(target, weapon, source, wasHurt);
    damageStatsAndHearts(target, oldHealth);
    causeFoodExhaustion(0.1f);
    return true;
}

} // namespace mc
