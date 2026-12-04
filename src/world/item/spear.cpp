#include "world/item/spear.hpp"

#include <algorithm>
#include <cmath>

#include "generated/behaviour.hpp"
#include "generated/packet_ids.hpp"
#include "network/connection.hpp"
#include "server/level/server_player.hpp"
#include "world/item/consumable.hpp"
#include "world/item/item_logic.hpp"

namespace mc::spear {

namespace {
// AttackRange.effectiveMinRange / effectiveMaxRange: creative players have their own; mobs scale.
float effectiveMinRange(const items::AttackRange& r, const LivingEntity& e) {
    if (auto* p = dynamic_cast<const ServerPlayer*>(&e)) return p->gameMode == GameType::Creative ? r.minCreativeReach : r.minReach;
    return r.minReach * r.mobFactor;
}
float effectiveMaxRange(const items::AttackRange& r, const LivingEntity& e) {
    if (auto* p = dynamic_cast<const ServerPlayer*>(&e)) return p->gameMode == GameType::Creative ? r.maxCreativeReach : r.maxReach;
    return r.maxReach * r.mobFactor;
}

std::optional<Vec3> clipBlocks(ServerLevel& level, Vec3 from, Vec3 to) { // Level.clipIncludingBorder (COLLIDER, Fluid.NONE)
    auto hit = level.clip(from.x, from.y, from.z, to.x, to.y, to.z, ServerLevel::ClipBlock::Collider, ServerLevel::ClipFluid::None);
    if (!hit) return std::nullopt;
    return Vec3{hit->x, hit->y, hit->z};
}

// Level.getEntities(except, box, matching): the non-player entities, then the players.
std::vector<Entity*> entitiesIn(ServerLevel& level, const Entity& except, const AABB& box, const std::function<bool(Entity&)>& matching) {
    std::vector<Entity*> out;
    for (Entity* e : level.entitiesIn<Entity>(box))
        if (e != &except && matching(*e)) out.push_back(e);
    for (ServerPlayer* p : level.players())
        if (p != &except && !p->removed && p->boundingBox().intersects(box) && matching(*p)) out.push_back(p);
    return out;
}

// KineticWeapon (minecraft:kinetic_weapon)
struct Condition {
    int maxDurationTicks = 0;
    float minSpeed = 0, minRelativeSpeed = 0;
    bool test(int ticksUsed, double attackerSpeed, double relativeSpeed, double entityFactor) const {
        return ticksUsed <= maxDurationTicks && attackerSpeed >= minSpeed * entityFactor && relativeSpeed >= minRelativeSpeed * entityFactor;
    }
};
struct KineticWeapon {
    int contactCooldownTicks = 10, delayTicks = 0;
    std::optional<Condition> dismountConditions, knockbackConditions, damageConditions;
    float forwardMovement = 0, damageMultiplier = 1;
    std::optional<SoundRef> sound, hitSound;
};

float floatOf(const nbt::Compound& c, std::string_view key, float def) {
    const nbt::Tag* t = c.get(key);
    return t ? static_cast<float>(t->asDouble()) : def;
}

std::optional<KineticWeapon> kineticWeapon(const ItemStack& stack) {
    auto v = items::effectiveComponent(stack, "minecraft:kinetic_weapon");
    const nbt::Compound* c = v ? v->asCompound() : nullptr;
    if (!c) return std::nullopt;
    KineticWeapon k;
    k.contactCooldownTicks = c->getInt("contact_cooldown_ticks", 10);
    k.delayTicks = c->getInt("delay_ticks", 0);
    auto condition = [&](std::string_view key) -> std::optional<Condition> {
        const nbt::Compound* cc = c->getCompound(key);
        if (!cc) return std::nullopt;
        return Condition{cc->getInt("max_duration_ticks"), floatOf(*cc, "min_speed", 0.0f), floatOf(*cc, "min_relative_speed", 0.0f)};
    };
    k.dismountConditions = condition("dismount_conditions");
    k.knockbackConditions = condition("knockback_conditions");
    k.damageConditions = condition("damage_conditions");
    k.forwardMovement = floatOf(*c, "forward_movement", 0.0f);
    k.damageMultiplier = floatOf(*c, "damage_multiplier", 1.0f);
    if (const nbt::Tag* t = c->get("sound")) k.sound = items::soundEventOf(*t);
    if (const nbt::Tag* t = c->get("hit_sound")) k.hitSound = items::soundEventOf(*t);
    return k;
}

// KineticWeapon.getMotion: blocks a tick, as blocks a second (TODO: a mob's root vehicle's)
Vec3 motionOf(const Entity& e) { return e.knownSpeed().scale(20.0); }
} // namespace

std::vector<Entity*> hitEntitiesAlong(ServerLevel& level, LivingEntity& attacker, const items::AttackRange& range,
                                      const std::function<bool(Entity&)>& matching) {
    Vec3 look = attacker.headLookAngle();
    Vec3 eye = attacker.eyePosition();
    Vec3 from = eye + look.scale(effectiveMinRange(range, attacker));
    double movementComponent = attacker.knownMovementOf().dot(look);
    Vec3 to = eye + look.scale(effectiveMaxRange(range, attacker) + std::max(0.0, movementComponent));
    float margin = range.hitboxMargin;
    if (auto hit = clipBlocks(level, eye, to)) {
        to = *hit;
        if (eye.distanceToSqr(to) < eye.distanceToSqr(from)) return {}; // (a block in the way)
    }
    // getManyEntityHitResult(includeFromEntity, projectSurfaceHitLocation)
    double half = margin / 2.0; // AABB.ofSize(from, margin, margin, margin)
    AABB area = AABB{from.x - half, from.y - half, from.z - half, from.x + half, from.y + half, from.z + half}
                    .expandTowards(to.x - from.x, to.y - from.y, to.z - from.z)
                    .inflate(1.0, 1.0, 1.0);
    std::vector<Entity*> hits;
    for (Entity* e : entitiesIn(level, attacker, area, matching)) {
        AABB box = e->boundingBox();
        if (box.contains(from) || box.clip(from, to)) {
            hits.push_back(e);
        } else if (margin > 0.0f) {
            auto outside = box.inflate(margin, margin, margin).clip(from, to);
            if (!outside) continue;
            Vec3 towards = box.center();
            if (auto blocked = clipBlocks(level, *outside, towards)) towards = *blocked;
            if (box.clip(*outside, towards)) hits.push_back(e);
        }
    }
    return hits;
}

bool canHitEntity(LivingEntity& jabber, Entity& target) {
    auto* living = dynamic_cast<LivingEntity*>(&target);
    // isInvulnerableToPiercingWeapon: permanently, or for a while (Entity.invulnerableTime: not the
    // damage cooldown; nothing ported sets it yet)
    if (target.invulnerable || !target.isAlive()) return false;
    // canBeHitByProjectile: alive and pickable (living entities; not spectators). (TODO: interactions)
    auto* player = dynamic_cast<ServerPlayer*>(&target);
    if (!living || (player && player->isSpectator())) return false;
    if (auto* jabbingPlayer = dynamic_cast<ServerPlayer*>(&jabber); jabbingPlayer && player && !jabbingPlayer->canHarmPlayer(*player)) return false;
    return true; // (TODO: isPassengerOfSameVehicle)
}

void piercingAttack(ServerLevel& level, LivingEntity& attacker, EquipmentSlot hand) {
    float damage = static_cast<float>(attacker.attributeValue(gen::attribute::ATTACK_DAMAGE));
    ItemStack weapon = attacker.itemBySlot(hand); // (a copy: the hits may break it)
    auto component = items::effectiveComponent(weapon, "minecraft:piercing_weapon");
    const nbt::Compound* c = component ? component->asCompound() : nullptr;
    bool dealsKnockback = !c || c->getBool("deals_knockback", true), dismounts = c && c->getBool("dismounts", false);
    items::SwingAnimation swing = items::attackAnimation(weapon);
    bool hitSomething = false;
    for (Entity* e : hitEntitiesAlong(level, attacker, attacker.attackRangeWith(weapon), [&](Entity& e) { return canHitEntity(attacker, e); }))
        hitSomething |= attacker.stabAttack(level, hand, *e, damage, true, dealsKnockback, dismounts);
    attacker.onAttack();
    attacker.postPiercingAttack(level);
    if (c) {
        if (const nbt::Tag* t = c->get("hit_sound"); t && hitSomething) // makeHitSound: for everyone
            level.playSound(-1, attacker.x, attacker.y, attacker.z, items::soundEventOf(*t), attacker.soundSource(), 1.0f, 1.0f);
        if (const nbt::Tag* t = c->get("sound")) // makeSound: the attacker's client plays its own
            level.playSound(attacker.id(), attacker.x, attacker.y, attacker.z, items::soundEventOf(*t), attacker.soundSource(), 1.0f, 1.0f);
    }
    attacker.swingAndResetAttackStrength(level, 0, swing, false);
}

void kineticDamageEntities(ServerLevel& level, const ItemStack& stack, int ticksRemaining, LivingEntity& user, EquipmentSlot slot) {
    auto weapon = kineticWeapon(stack);
    if (!weapon) return;
    int ticksUsed = items::useDuration(stack) - ticksRemaining;
    if (ticksUsed < weapon->delayTicks) return;
    ticksUsed -= weapon->delayTicks;
    Vec3 look = user.lookAngle();
    double attackerSpeed = look.dot(motionOf(user));
    float actionFactor = dynamic_cast<ServerPlayer*>(&user) ? 1.0f : 0.2f;
    double baseMobDamage = user.attributes().baseValue(gen::attribute::ATTACK_DAMAGE);
    bool affected = false;
    for (Entity* e : hitEntitiesAlong(level, user, user.attackRangeWith(stack), [&](Entity& e) { return canHitEntity(user, e); })) {
        if (user.wasRecentlyStabbed(level, *e, weapon->contactCooldownTicks)) continue;
        user.rememberStabbedEntity(level, *e);
        double relativeSpeed = std::max(0.0, attackerSpeed - look.dot(motionOf(*e)));
        auto test = [&](const std::optional<Condition>& c) { return c && c->test(ticksUsed, attackerSpeed, relativeSpeed, actionFactor); };
        bool dealsDismount = test(weapon->dismountConditions), dealsKnockback = test(weapon->knockbackConditions),
             dealsDamage = test(weapon->damageConditions);
        if (dealsDismount || dealsKnockback || dealsDamage) {
            float damage = static_cast<float>(baseMobDamage) + static_cast<float>(std::floor(relativeSpeed * weapon->damageMultiplier));
            affected |= user.stabAttack(level, slot, *e, damage, dealsDamage, dealsKnockback, dealsDismount);
        }
    }
    if (affected) { // broadcastEntityEvent(2): the hit feedback (TODO: the SPEAR_MOBS advancement trigger)
        Packet p(packets::play_cb::ENTITY_EVENT);
        p.writeInt(user.id());
        p.writeByte(2);
        level.sendToTrackingPlayersAndSelf(user, p);
    }
}

void kineticUseSound(ServerLevel& level, const ItemStack& stack, LivingEntity& user) {
    if (auto weapon = kineticWeapon(stack); weapon && weapon->sound)
        level.playSound(user.id(), user.x, user.y, user.z, *weapon->sound, user.soundSource(), 1.0f, 1.0f);
}

} // namespace mc::spear
