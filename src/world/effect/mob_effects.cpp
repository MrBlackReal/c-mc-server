#include "world/effect/mob_effects.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>
#include <random>
#include <cmath>

#include "core/registries.hpp"
#include "generated/behaviour.hpp"
#include "server/level/server_level.hpp"
#include "server/level/server_player.hpp"
#include "world/damagesource/damage_source.hpp"
#include "world/entity/living_entity.hpp"
#include "world/level/block/block_state.hpp"

namespace mc::mob_effects {

namespace {
namespace fx = gen::mob_effect;

// Java's int shifts use the low five bits of the distance.
int32_t javaShl(int32_t v, int distance) { return static_cast<int32_t>(static_cast<uint32_t>(v) << (distance & 31)); }
int32_t javaShr(int32_t v, int distance) { return v >> (distance & 31); }

// RegenerationMobEffect, PoisonMobEffect, WitherMobEffect: every `base >> amplifier` ticks.
bool everyInterval(int base, int tickCount, int amplifier) {
    int interval = javaShr(base, amplifier);
    return interval > 0 ? tickCount % interval == 0 : true;
}

// LivingEntity.isInvertedHealAndHarm: the undead.
bool invertedHealAndHarm(const LivingEntity& mob) {
    return registries::hasTag("minecraft:entity_type", mob.entityType().name, "minecraft:inverted_healing_and_harm");
}
} // namespace

bool isInstantaneous(int effect) { return effect == fx::INSTANT_HEALTH || effect == fx::INSTANT_DAMAGE || effect == fx::SATURATION; }

bool shouldApplyEffectTickThisTick(int effect, int tickCount, int amplifier) {
    if (isInstantaneous(effect)) return tickCount >= 1; // InstantaneousMobEffect
    switch (effect) {
    case fx::REGENERATION: return everyInterval(50, tickCount, amplifier);
    case fx::POISON: return everyInterval(25, tickCount, amplifier);
    case fx::WITHER: return everyInterval(40, tickCount, amplifier);
    case fx::HUNGER:
    case fx::ABSORPTION: return true;
    // TODO: bad omen (raids, with villages) and raid omen.
    default: return false;
    }
}

bool applyEffectTick(ServerLevel& level, LivingEntity& mob, int effect, int amplifier) {
    switch (effect) {
    case fx::REGENERATION:
        if (mob.health() < mob.maxHealth()) mob.heal(1.0f);
        return true;
    case fx::POISON:
        if (mob.health() > 1.0f) mob.hurt(level, damage_sources::magic(), 1.0f);
        return true;
    case fx::WITHER:
        mob.hurt(level, damage_sources::wither(), 1.0f);
        return true;
    case fx::HUNGER:
        if (auto* player = dynamic_cast<ServerPlayer*>(&mob)) player->causeFoodExhaustion(0.005f * static_cast<float>(amplifier + 1));
        return true;
    case fx::ABSORPTION: return mob.absorptionAmount() > 0.0f; // (ends once it's used up)
    case fx::INSTANT_HEALTH:
    case fx::INSTANT_DAMAGE: // HealOrHarmMobEffect
        if ((effect == fx::INSTANT_DAMAGE) == invertedHealAndHarm(mob))
            mob.heal(static_cast<float>(std::max(javaShl(4, amplifier), 0)));
        else
            mob.hurt(level, damage_sources::magic(), static_cast<float>(javaShl(6, amplifier)));
        return true;
    case fx::SATURATION:
        if (auto* player = dynamic_cast<ServerPlayer*>(&mob)) player->foodData.eat(amplifier + 1, 1.0f);
        return true;
    default: return true;
    }
}

void onEffectStarted(LivingEntity& mob, int effect, int amplifier) {
    if (effect == fx::ABSORPTION) // AbsorptionMobEffect
        mob.setAbsorptionAmount(std::max(mob.absorptionAmount(), static_cast<float>(4 * (1 + amplifier))));
}

void onMobKilled(ServerLevel& level, LivingEntity& mob, int effect, int /*amplifier*/) {
    if (effect != fx::WEAVING) return;
    // WeavingMobEffect: players always, mobs with mob_griefing
    if (!dynamic_cast<ServerPlayer*>(&mob) && !level.gameRules().getBool(GameRules::MobGriefing)) return;
    auto& r = level.random();
    auto nextInt = [&](int bound) { return std::uniform_int_distribution<int>(0, bound - 1)(r); };
    int cobwebs = 2 + nextInt(2); // Mth.randomBetweenInclusive(random, 2, 3)
    BlockPos center{static_cast<int>(std::floor(mob.x)), static_cast<int>(std::floor(mob.y)), static_cast<int>(std::floor(mob.z))};
    std::vector<BlockPos> chosen;
    for (int i = 0; i < 15; i++) { // BlockPos.randomInCube(random, 15, pos, 1)
        BlockPos p{center.x - 1 + nextInt(3), center.y - 1 + nextInt(3), center.z - 1 + nextInt(3)};
        BlockPos below = p.below();
        if (std::find(chosen.begin(), chosen.end(), p) == chosen.end() && blocks::canBeReplaced(level.getBlockState(p)) &&
            blocks::isFaceSturdy(level.getBlockState(below), Direction::Up)) {
            chosen.push_back(p);
            if (static_cast<int>(chosen.size()) >= cobwebs) break;
        }
    }
    // A HashSet: iterated by bucket (Vec3i.hashCode, spread, 16 buckets), then insertion order.
    auto bucket = [](BlockPos p) {
        uint32_t h = (static_cast<uint32_t>(p.y) + static_cast<uint32_t>(p.z) * 31u) * 31u + static_cast<uint32_t>(p.x);
        return (h ^ (h >> 16)) & 15u;
    };
    std::stable_sort(chosen.begin(), chosen.end(), [&](BlockPos a, BlockPos b) { return bucket(a) < bucket(b); });
    for (BlockPos p : chosen) {
        level.setBlock(p, blocks::defaultState(gen::block::COBWEB), ServerLevel::kUpdateAll);
        level.levelEvent(3018, p, 0);
    }
}

void onEffectAdded(LivingEntity& mob, int effect, int /*amplifier*/) {
    const char* sound = effect == fx::BAD_OMEN     ? "minecraft:event.mob_effect.bad_omen"
                        : effect == fx::TRIAL_OMEN ? "minecraft:event.mob_effect.trial_omen"
                        : effect == fx::RAID_OMEN  ? "minecraft:event.mob_effect.raid_omen"
                                                   : nullptr;
    if (!sound) return;
    auto* player = dynamic_cast<ServerPlayer*>(&mob); // TODO: other living entities, with a level of their own (mobs)
    if (!player) return;
    player->level().playSound(-1, mob.x, mob.y, mob.z, registries::id("minecraft:sound_event", sound).value_or(-1), ServerLevel::kSoundSourcePlayers, 1.0f, 1.0f);
}

} // namespace mc::mob_effects
