#include "world/item/combat_components.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

#include "server/level/server_player.hpp"
#include "world/damagesource/damage_source.hpp"
#include "world/entity/living_entity.hpp"
#include "world/item/consumable.hpp"
#include "world/item/item_logic.hpp"

namespace mc::items {

namespace {
float getFloat(const nbt::Compound& c, std::string_view key, float def) {
    return c.contains(key) ? static_cast<float>(c.getDouble(key)) : def;
}

SwingAnimation swingAnimation(const ItemStack& stack, std::string_view component) {
    SwingAnimation a;
    auto v = effectiveComponent(stack, component);
    if (!v || !v->asCompound()) return a; // SwingAnimation.DEFAULT
    const nbt::Compound& c = *v->asCompound();
    std::string type = c.getString("type", "whack");
    a.type = type == "none" ? 0 : type == "stab" ? 2 : 1;
    a.duration = c.getInt("duration", 6);
    return a;
}
} // namespace

SwingAnimation attackAnimation(const ItemStack& stack) { return swingAnimation(stack, "minecraft:attack_animation"); }
SwingAnimation interactAnimation(const ItemStack& stack) { return swingAnimation(stack, "minecraft:interact_animation"); }

std::optional<Weapon> weapon(const ItemStack& stack) {
    auto v = effectiveComponent(stack, "minecraft:weapon");
    if (!v) return std::nullopt;
    Weapon w;
    if (const nbt::Compound* c = v->asCompound()) {
        w.itemDamagePerAttack = c->getInt("item_damage_per_attack", 1);
        w.disableBlockingForSeconds = getFloat(*c, "disable_blocking_for_seconds", 0.0f);
    }
    return w;
}

std::optional<AttackRange> attackRange(const ItemStack& stack) {
    auto v = effectiveComponent(stack, "minecraft:attack_range");
    if (!v) return std::nullopt;
    AttackRange r;
    if (const nbt::Compound* c = v->asCompound()) {
        r.minReach = getFloat(*c, "min_reach", r.minReach);
        r.maxReach = getFloat(*c, "max_reach", r.maxReach);
        r.minCreativeReach = getFloat(*c, "min_creative_reach", r.minCreativeReach);
        r.maxCreativeReach = getFloat(*c, "max_creative_reach", r.maxCreativeReach);
        r.hitboxMargin = getFloat(*c, "hitbox_margin", r.hitboxMargin);
        r.mobFactor = getFloat(*c, "mob_factor", r.mobFactor);
    }
    return r;
}

bool damageTypeSetContains(const nbt::Tag& set, const DamageSource& source) {
    auto one = [&](std::string_view id) { return id.starts_with('#') ? source.isTag(id.substr(1)) : source.is(id); };
    if (const std::string* s = set.asString()) return one(*s);
    if (const nbt::List* l = set.asList())
        for (const nbt::Tag& t : l->items)
            if (const std::string* s = t.asString(); s && one(*s)) return true;
    return false;
}

// ---------------------------------------------------------------- BlocksAttacks

float BlocksAttacks::DamageReduction::resolve(const DamageSource& source, float dealtDamage, double angle) const {
    if (angle > static_cast<float>(std::numbers::pi / 180.0) * horizontalBlockingAngle) return 0.0f;
    if (type && !damageTypeSetContains(*type, source)) return 0.0f;
    return std::clamp(base + factor * dealtDamage, 0.0f, dealtDamage);
}

int BlocksAttacks::ItemDamageFunction::apply(float dealtDamage) const {
    return dealtDamage < threshold ? 0 : static_cast<int>(std::floor(base + factor * dealtDamage));
}

std::optional<BlocksAttacks> BlocksAttacks::of(const ItemStack& stack) {
    auto v = effectiveComponent(stack, "minecraft:blocks_attacks");
    if (!v) return std::nullopt;
    BlocksAttacks b;
    const nbt::Compound* c = v->asCompound();
    if (!c) return b;
    b.blockDelaySeconds = getFloat(*c, "block_delay_seconds", 0.0f);
    b.disableCooldownScale = getFloat(*c, "disable_cooldown_scale", 1.0f);
    if (const nbt::List* l = c->getList("damage_reductions")) {
        b.damageReductions.clear();
        for (const nbt::Tag& t : l->items) {
            const nbt::Compound* r = t.asCompound();
            if (!r) continue;
            DamageReduction d;
            d.horizontalBlockingAngle = getFloat(*r, "horizontal_blocking_angle", 90.0f);
            if (const nbt::Tag* type = r->get("type")) d.type = *type;
            d.base = getFloat(*r, "base", 0.0f);
            d.factor = getFloat(*r, "factor", 0.0f);
            b.damageReductions.push_back(std::move(d));
        }
    }
    if (const nbt::Compound* d = c->getCompound("item_damage")) {
        b.itemDamage.threshold = getFloat(*d, "threshold", 1.0f);
        b.itemDamage.base = getFloat(*d, "base", 0.0f);
        b.itemDamage.factor = getFloat(*d, "factor", 1.0f);
    }
    if (const nbt::Tag* t = c->get("bypassed_by")) b.bypassedBy = *t;
    if (const nbt::Tag* t = c->get("block_sound")) b.blockSound = soundEventOf(*t);
    if (const nbt::Tag* t = c->get("disabled_sound")) b.disableSound = soundEventOf(*t);
    return b;
}

int BlocksAttacks::blockDelayTicks() const { return static_cast<int>(std::lround(blockDelaySeconds * 20.0f)); }

float BlocksAttacks::resolveBlockedDamage(const DamageSource& source, float dealtDamage, double angle) const {
    float blocked = 0.0f;
    for (const auto& r : damageReductions) blocked += r.resolve(source, dealtDamage, angle);
    return std::clamp(blocked, 0.0f, dealtDamage);
}

void BlocksAttacks::onBlocked(ServerLevel& level, LivingEntity& user) const {
    if (!blockSound) return;
    float pitch = 0.8f + std::uniform_real_distribution<float>(0.0f, 1.0f)(level.random()) * 0.4f;
    level.playSound(-1, user.x, user.y, user.z, *blockSound, user.soundSource(), 1.0f, pitch);
}

void BlocksAttacks::disable(ServerLevel& level, LivingEntity& user, float baseSeconds, const ItemStack& blockingWith) const {
    float seconds = baseSeconds * disableCooldownScale; // disableBlockingForTicks
    int ticks = seconds > 0.0f ? static_cast<int>(std::lround(seconds * 20.0f)) : 0;
    if (ticks <= 0) return;
    if (auto* player = dynamic_cast<ServerPlayer*>(&user)) player->cooldowns.addCooldown(blockingWith, ticks);
    user.stopUsingItem();
    if (disableSound) {
        float pitch = 0.8f + std::uniform_real_distribution<float>(0.0f, 1.0f)(level.random()) * 0.4f;
        level.playSound(-1, user.x, user.y, user.z, *disableSound, user.soundSource(), 0.8f, pitch);
    }
}

void BlocksAttacks::hurtBlockingItem(ServerLevel& level, LivingEntity& user, int hand, float damage) const {
    if (!dynamic_cast<ServerPlayer*>(&user)) return; // (and Stats.ITEM_USED)
    int itemDamage = this->itemDamage.apply(damage);
    if (itemDamage > 0) user.hurtAndBreak(level, user.itemInHand(hand), itemDamage, hand == 1 ? EquipmentSlot::OffHand : EquipmentSlot::MainHand);
}

} // namespace mc::items
