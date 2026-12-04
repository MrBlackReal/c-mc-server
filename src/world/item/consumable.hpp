#pragma once

#include <optional>
#include <string>

#include "nbt/tag.hpp"
#include "server/level/server_level.hpp"
#include "world/item/item_stack.hpp"

namespace mc {

class LivingEntity;
class ServerLevel;

// net.minecraft.world.item.component.Consumable (the minecraft:consumable component) and what
// consuming does: the ConsumableListener components (food, potion contents, suspicious stew
// effects, ominous bottle amplifier), the ConsumeEffects, and the use remainder.
struct Consumable {
    float consumeSeconds = 1.6f;
    bool drink = false; // animation "drink" (else eating, as far as sounds go)
    SoundRef sound; // entity.generic.eat by default
    bool hasConsumeParticles = true;
    nbt::List onConsumeEffects;

    // The stack's component, with the codec's defaults filled in; empty if it has none.
    static std::optional<Consumable> of(const ItemStack& stack);

    int consumeTicks() const { return static_cast<int>(consumeSeconds * 20.0f); }
    // A player can eat food only when hungry (or creative, or can_always_eat); drinks always.
    bool canConsume(LivingEntity& user, const ItemStack& stack) const;
    // Every 4 ticks once past the first 21.875% of the use time (ItemStack.onUseTick).
    bool shouldEmitParticlesAndSounds(int useItemRemainingTicks) const;
    // The eating or drinking sound (the particles are the clients' own).
    void emitParticlesAndSounds(ServerLevel& level, LivingEntity& user) const;
    // Consumable.onConsume: the listeners and effects, then one item fewer (not for creative).
    void onConsume(ServerLevel& level, LivingEntity& user, ItemStack& stack) const;
};

namespace items {
// SoundEvent.CODEC: a registered sound event by name, or a direct {sound_id, range} event.
SoundRef soundEventOf(const nbt::Tag& tag);
// Item.getUseDuration: the consume time, 72000 for shields and spears, else 0.
// TODO: bows, crossbows, tridents, spyglasses, horns, brushes, bundles, ender eyes.
int useDuration(const ItemStack& stack);
// ItemStack.applyAfterUseComponentSideEffects: `result` becomes the use remainder when the use
// took the last item; when items are left, the remainder goes to the user's inventory (or is
// dropped); then use_cooldown starts. `before` is the stack as it was before the use.
ItemStack afterUse(LivingEntity& user, ItemStack result, const ItemStack& before);
} // namespace items

// ConsumeEffect.apply for each entry of a list (consumables' on_consume_effects, the totem's
// death_effects): apply_effects, remove_effects, clear_all_effects, teleport_randomly, play_sound.
void applyConsumeEffects(ServerLevel& level, LivingEntity& user, const nbt::List& effects);

} // namespace mc
