#pragma once

#include <functional>
#include <vector>

#include "world/entity/living_entity.hpp"
#include "world/item/combat_components.hpp"

namespace mc::spear {

// ProjectileUtil.getHitEntitiesAlong(attacker, attackRange, matching, COLLIDER): every entity the
// weapon's reach passes through, from its min to its max reach along where the head looks (further
// by how fast the attacker moves that way), unless a block is nearer than the min reach.
std::vector<Entity*> hitEntitiesAlong(ServerLevel& level, LivingEntity& attacker, const items::AttackRange& range,
                                      const std::function<bool(Entity&)>& matching);

// PiercingWeapon.canHitEntity: alive, pickable, not invulnerable; players only where pvp allows.
bool canHitEntity(LivingEntity& jabber, Entity& target);

// PiercingWeapon.attack (ServerboundPlayerActionPacket STAB): a jab at everything along the reach.
void piercingAttack(ServerLevel& level, LivingEntity& attacker, EquipmentSlot hand);

// KineticWeapon.damageEntities (ItemStack.onUseTick): a charge with the spear held out hits what it
// runs into, by how fast it goes compared to them, once per contact cooldown each.
void kineticDamageEntities(ServerLevel& level, const ItemStack& stack, int ticksRemaining, LivingEntity& user, EquipmentSlot slot);

// KineticWeapon.makeSound: the sound of starting a charge, for everyone but the user.
void kineticUseSound(ServerLevel& level, const ItemStack& stack, LivingEntity& user);

} // namespace mc::spear
