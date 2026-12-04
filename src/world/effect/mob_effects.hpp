#pragma once

namespace mc {

class LivingEntity;
class ServerLevel;

// What the MobEffect subclasses do (world/effect/*MobEffect.java), by minecraft:mob_effect id:
// the effects that act each tick or when they start. The rest only bring attribute modifiers
// (gen::kEffectModifiers) or are read where they matter (night vision, levitation, ...).
namespace mob_effects {

// InstantaneousMobEffect: instant health, instant damage and saturation.
bool isInstantaneous(int effect);
// MobEffect.shouldApplyEffectTickThisTick: `tickCount` is the remaining duration (the entity's
// tick count for infinite effects).
bool shouldApplyEffectTickThisTick(int effect, int tickCount, int amplifier);
// MobEffect.applyEffectTick: false ends the effect (absorption once it's used up).
bool applyEffectTick(ServerLevel& level, LivingEntity& mob, int effect, int amplifier);
// MobEffect.onEffectStarted: each time it's given, even when it changes nothing.
void onEffectStarted(LivingEntity& mob, int effect, int amplifier);
// MobEffect.onEffectAdded: when it wasn't active before (the omens' sounds).
void onEffectAdded(LivingEntity& mob, int effect, int amplifier);
// MobEffect.onMobRemoved for an entity removed as KILLED (LivingEntity.triggerOnDeathMobEffects):
// weaving's cobwebs. TODO (5): oozing's slimes; infested's silverfish (onMobHurt).
void onMobKilled(ServerLevel& level, LivingEntity& mob, int effect, int amplifier);

} // namespace mob_effects
} // namespace mc
