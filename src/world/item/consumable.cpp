#include "world/item/consumable.hpp"

#include <algorithm>
#include <cmath>
#include <random>

#include "core/registries.hpp"
#include "generated/behaviour.hpp"
#include "server/level/server_level.hpp"
#include "server/level/server_player.hpp"
#include "world/effect/mob_effect_instance.hpp"
#include "world/effect/mob_effects.hpp"
#include "world/entity/living_entity.hpp"
#include "world/item/item_logic.hpp"
#include "world/item/item_nbt.hpp"
#include "world/level/storage/loot/loot_tables.hpp"

namespace mc {

namespace {
float nextFloat(std::mt19937& r) { return std::uniform_real_distribution<float>(0.0f, 1.0f)(r); }
float triangle(std::mt19937& r, float mean, float spread) { return mean + spread * (nextFloat(r) - nextFloat(r)); }
float randomBetween(std::mt19937& r, float min, float max) { return nextFloat(r) * (max - min) + min; }

int32_t soundId(std::string_view name) { return registries::id("minecraft:sound_event", name).value_or(-1); }

// A HolderSet<MobEffect>: one id, a list of ids, or "#tag".
std::vector<int> effectSet(const nbt::Tag& tag) {
    std::vector<int> out;
    auto one = [&](std::string_view name) {
        if (name.starts_with("#")) {
            for (auto e : loot::registryTagEntries("minecraft:mob_effect", name.substr(1)))
                if (auto id = registries::id("minecraft:mob_effect", e)) out.push_back(*id);
        } else if (auto id = registries::id("minecraft:mob_effect", name)) {
            out.push_back(*id);
        }
    };
    if (const std::string* s = tag.asString()) one(*s);
    else if (const nbt::List* l = tag.asList())
        for (const auto& e : l->items)
            if (e.asString()) one(*e.asString());
    return out;
}

// PotionContents.applyToLivingEntity: instant effects act now, the rest are added.
void applyEffect(ServerLevel& level, LivingEntity& user, MobEffectInstance effect) {
    if (mob_effects::isInstantaneous(effect.effect))
        mob_effects::applyEffectTick(level, user, effect.effect, effect.amplifier); // (applyInstantaneousEffect at scale 1, its own player as source)
    else
        user.addEffect(std::move(effect));
}

void potionContentsOnConsume(ServerLevel& level, LivingEntity& user, const ItemStack& stack) {
    auto contents = items::effectiveComponent(stack, "minecraft:potion_contents");
    if (!contents) return;
    float scale = 1.0f;
    if (auto s = items::effectiveComponent(stack, "minecraft:potion_duration_scale")) scale = static_cast<float>(s->asDouble());
    // MobEffectInstance.withScaledDuration (infinite stays infinite)
    auto scaled = [&](MobEffectInstance e) {
        if (!e.isInfiniteDuration()) e.duration = std::max(static_cast<int>(std::floor(static_cast<float>(e.duration) * scale)), 1);
        return e;
    };
    std::string potion;
    const nbt::List* custom = nullptr;
    if (const std::string* s = contents->asString()) potion = *s;
    else if (const nbt::Compound* c = contents->asCompound()) {
        potion = c->getString("potion");
        custom = c->getList("custom_effects");
    }
    if (auto id = registries::id("minecraft:potion", potion); id && *id >= 0 && static_cast<size_t>(*id) < gen::kPotionEffects.size())
        for (const auto& e : gen::kPotionEffects[*id])
            applyEffect(level, user, scaled(MobEffectInstance(e.effect, e.duration, e.amplifier, e.ambient, e.visible, e.showIcon)));
    if (custom)
        for (const auto& e : custom->items)
            if (const nbt::Compound* c = e.asCompound())
                if (auto effect = MobEffectInstance::load(*c)) applyEffect(level, user, scaled(std::move(*effect)));
}
} // namespace

// SoundEvent.CODEC: a registered sound event by name, or a direct {sound_id, range} event.
SoundRef items::soundEventOf(const nbt::Tag& tag) {
    SoundRef ref;
    if (const std::string* s = tag.asString()) {
        ref.id = soundId(*s);
    } else if (const nbt::Compound* c = tag.asCompound()) {
        ref.direct = c->getString("sound_id");
        if (ref.direct.find(':') == std::string::npos) ref.direct = "minecraft:" + ref.direct;
        if (c->contains("range")) ref.range = static_cast<float>(c->getDouble("range"));
    }
    return ref;
}

std::optional<Consumable> Consumable::of(const ItemStack& stack) {
    if (stack.isEmpty()) return std::nullopt;
    auto tag = items::effectiveComponent(stack, "minecraft:consumable");
    if (!tag) return std::nullopt;
    Consumable c;
    c.sound.id = soundId("minecraft:entity.generic.eat");
    if (const nbt::Compound* t = tag->asCompound()) {
        if (t->contains("consume_seconds")) c.consumeSeconds = static_cast<float>(t->getDouble("consume_seconds"));
        c.drink = t->getString("animation") == "drink";
        if (const nbt::Tag* s = t->get("sound")) c.sound = items::soundEventOf(*s);
        if (t->contains("has_consume_particles")) c.hasConsumeParticles = t->getBool("has_consume_particles");
        if (const nbt::List* l = t->getList("on_consume_effects")) c.onConsumeEffects = *l;
    }
    return c;
}

bool Consumable::canConsume(LivingEntity& user, const ItemStack& stack) const {
    auto food = items::effectiveComponent(stack, "minecraft:food");
    auto* player = dynamic_cast<ServerPlayer*>(&user);
    if (!food || !player) return true;
    const nbt::Compound* f = food->asCompound();
    return player->canEat(f && f->getBool("can_always_eat"));
}

bool Consumable::shouldEmitParticlesAndSounds(int useItemRemainingTicks) const {
    int usedFor = consumeTicks() - useItemRemainingTicks;
    int wait = static_cast<int>(static_cast<float>(consumeTicks()) * 0.21875f);
    return usedFor > wait && useItemRemainingTicks % 4 == 0;
}

void Consumable::emitParticlesAndSounds(ServerLevel& level, LivingEntity& user) const {
    auto& r = level.random();
    float eatVolume = std::uniform_int_distribution<int>(0, 1)(r) ? 0.5f : 1.0f;
    float eatPitch = triangle(r, 1.0f, 0.2f);
    float drinkPitch = randomBetween(r, 0.9f, 1.0f);
    // (spawnItemParticles: clients make their own) Player.playSound: not to the player itself
    user.playSound(level, sound, drink ? 0.5f : eatVolume, drink ? drinkPitch : eatPitch);
}

void Consumable::onConsume(ServerLevel& level, LivingEntity& user, ItemStack& stack) const {
    emitParticlesAndSounds(level, user);
    // The ConsumableListener components, in DataComponents order (stack.getAllOfType).
    if (auto food = items::effectiveComponent(stack, "minecraft:food")) { // FoodProperties.onConsume
        auto& r = level.random();
        level.playSound(-1, user.x, user.y, user.z, sound, 6 /* NEUTRAL */, 1.0f, triangle(r, 1.0f, 0.4f));
        if (auto* player = dynamic_cast<ServerPlayer*>(&user)) {
            const nbt::Compound* f = food->asCompound();
            player->foodData.eatProperties(f ? f->getInt("nutrition") : 0, f ? static_cast<float>(f->getDouble("saturation")) : 0.0f);
            level.playSound(-1, player->x, player->y, player->z, soundId("minecraft:entity.player.burp"), ServerLevel::kSoundSourcePlayers, 0.5f,
                            randomBetween(r, 0.9f, 1.0f));
        }
    }
    potionContentsOnConsume(level, user, stack);
    if (auto stew = items::effectiveComponent(stack, "minecraft:suspicious_stew_effects"))
        if (const nbt::List* l = stew->asList())
            for (const auto& e : l->items)
                if (const nbt::Compound* c = e.asCompound())
                    if (auto id = registries::id("minecraft:mob_effect", c->getString("id")))
                        user.addEffect(MobEffectInstance(*id, c->getInt("duration", 160)));
    if (auto omen = items::effectiveComponent(stack, "minecraft:ominous_bottle_amplifier"))
        user.addEffect(MobEffectInstance(gen::mob_effect::BAD_OMEN, 120000, static_cast<int>(omen->asLong()), false, false, true));
    applyConsumeEffects(level, user, onConsumeEffects);
    if (!user.hasInfiniteMaterials()) stack.shrink(1); // ItemStack.consume
}

int items::useDuration(const ItemStack& stack) {
    if (auto c = Consumable::of(stack)) return c->consumeTicks();
    return items::hasComponent(stack, "minecraft:blocks_attacks") || items::hasComponent(stack, "minecraft:kinetic_weapon") ? 72000 : 0;
}

ItemStack items::afterUse(LivingEntity& user, ItemStack result, const ItemStack& before) {
    auto remainder = items::effectiveComponent(before, "minecraft:use_remainder"); // UseRemainder.convertIntoRemainder
    if (remainder && !user.hasInfiniteMaterials() && result.count < before.count) {
        const nbt::Compound* t = remainder->asCompound();
        if (auto created = t ? item_nbt::read(*t) : std::nullopt) {
            if (result.isEmpty()) result = *created;
            else user.handleExtraItemsCreatedOnUse(*created);
        }
    }
    if (auto cooldown = items::effectiveComponent(before, "minecraft:use_cooldown")) // UseCooldown.apply
        if (auto* player = dynamic_cast<ServerPlayer*>(&user))
            if (const nbt::Compound* c = cooldown->asCompound())
                player->cooldowns.addCooldown(before, static_cast<int>(static_cast<float>(c->getDouble("seconds")) * 20.0f));
    return result;
}

void applyConsumeEffects(ServerLevel& level, LivingEntity& user, const nbt::List& effects) {
    for (const auto& e : effects.items) {
        const nbt::Compound* c = e.asCompound();
        if (!c) continue;
        std::string type = c->getString("type");
        if (type == "minecraft:apply_effects") {
            if (nextFloat(level.random()) >= static_cast<float>(c->getDouble("probability", 1.0))) continue;
            if (const nbt::List* l = c->getList("effects"))
                for (const auto& x : l->items)
                    if (const nbt::Compound* ec = x.asCompound())
                        if (auto effect = MobEffectInstance::load(*ec)) user.addEffect(std::move(*effect));
        } else if (type == "minecraft:remove_effects") {
            if (const nbt::Tag* set = c->get("effects"))
                for (int effect : effectSet(*set)) user.removeEffect(effect);
        } else if (type == "minecraft:clear_all_effects") {
            user.removeAllEffects();
        } else if (type == "minecraft:play_sound") {
            if (const nbt::Tag* s = c->get("sound")) {
                // (user.blockPosition(): the block's centre)
                BlockPos pos{static_cast<int>(std::floor(user.x)), static_cast<int>(std::floor(user.y)), static_cast<int>(std::floor(user.z))};
                level.playSound(-1, pos.x + 0.5, pos.y + 0.5, pos.z + 0.5, items::soundEventOf(*s),
                                dynamic_cast<ServerPlayer*>(&user) ? ServerLevel::kSoundSourcePlayers : 6, 1.0f, 1.0f);
            }
        } else if (type == "minecraft:teleport_randomly") { // TeleportRandomlyConsumeEffect
            float diameter = c->contains("diameter") ? static_cast<float>(c->getDouble("diameter")) : 16.0f;
            bool directional = c->getBool("directional_particles", true);
            std::uniform_real_distribution<double> d(0.0, 1.0);
            auto invalid = [](BlockStateId s) { return blocks::stateHasTag(s, "minecraft:consumable_does_not_teleport_to"); };
            for (int attempt = 0; attempt < 16; attempt++) {
                double tx = user.x + (d(level.random()) - 0.5) * diameter;
                double ty = std::clamp(user.y + (d(level.random()) - 0.5) * diameter, static_cast<double>(level.minY()),
                                       static_cast<double>(level.maxY())); // (minY + logicalHeight - 1)
                double tz = user.z + (d(level.random()) - 0.5) * diameter;
                double ox = user.x, oy = user.y, oz = user.z;
                if (!user.randomTeleport(level, tx, ty, tz, true, invalid)) continue;
                // (GameEvent.TELEPORT) foxes: entity.fox.teleport, NEUTRAL
                level.playSound(-1, user.x, user.y, user.z, soundId("minecraft:item.chorus_fruit.teleport"), ServerLevel::kSoundSourcePlayers, 1.0f, 1.0f);
                if (directional) {
                    auto cell = [](double v) { return static_cast<int>(std::floor(v)); };
                    BlockPos origin{cell(ox), cell(oy), cell(oz)}, target{cell(user.x), cell(user.y), cell(user.z)};
                    // BlockUtil.clampedPackDifferenceInPosition(origin, target, 127, 127, 127)
                    auto clampDiff = [](int a, int b) { return std::clamp(b - a, -127, 127) + 127; };
                    int packed = clampDiff(origin.x, target.x) << 16 | clampDiff(origin.y, target.y) << 8 | clampDiff(origin.z, target.z);
                    level.levelEvent(2017, origin, packed);
                }
                user.resetFallDistance();
                user.resetCurrentImpulseContext();
                break;
            }
        }
    }
}

} // namespace mc
