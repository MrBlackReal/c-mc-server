#include "world/entity/living_entity.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <random>

#include "core/component/codec.hpp"
#include "core/registries.hpp"
#include "generated/behaviour.hpp"
#include "generated/packet_ids.hpp"
#include "network/connection.hpp"
#include "util/mth.hpp"
#include "server/level/server_level.hpp"
#include "server/level/server_player.hpp"
#include "world/entity/dismount_helper.hpp"
#include "world/entity/experience_orb.hpp"
#include "world/effect/mob_effects.hpp"
#include "world/item/combat_components.hpp"
#include "world/item/consumable.hpp"
#include "world/item/enchantment/enchantment_helper.hpp"
#include "world/item/spear.hpp"
#include "world/level/block/block_state.hpp"
#include "world/level/material/fluids.hpp"
#include "world/item/item_logic.hpp"

namespace mc {

namespace {
float nextFloat(std::mt19937& r) { return std::uniform_real_distribution<float>(0.0f, 1.0f)(r); }
double nextDouble(std::mt19937& r) { return std::uniform_real_distribution<double>(0.0, 1.0)(r); }
namespace d = gen::entity_data::LivingEntity;
using SED = SynchedEntityData;

// DATA_EFFECT_PARTICLES: a List<ParticleOptions> (count, then each particle).
SED::Bytes particleList(const std::vector<const MobEffectInstance*>& effects) {
    ByteWriter w;
    w.writeVarInt(static_cast<int32_t>(effects.size()));
    for (const MobEffectInstance* e : effects) e->writeParticle(w);
    return std::move(w.data());
}
} // namespace

LivingEntity::LivingEntity(int typeId, int id, UUID uuid, double x, double y, double z)
    : Entity(typeId, id, uuid, x, y, z), attributes_(gen::kEntityTypes[typeId].attributes) {
    entityData.define(d::DATA_LIVING_ENTITY_FLAGS, SED::byteValue(0));
    entityData.define(d::DATA_EFFECT_PARTICLES, particleList({}));
    entityData.define(d::DATA_EFFECT_AMBIENCE_ID, SED::boolValue(false));
    entityData.define(d::DATA_ARROW_COUNT_ID, SED::varInt(0));
    entityData.define(d::DATA_STINGER_COUNT_ID, SED::varInt(0));
    entityData.define(d::DATA_HEALTH_ID, SED::floatValue(1.0f));
    entityData.define(d::SLEEPING_POS_ID, SED::optionalBlockPos(std::nullopt));
    setHealth(maxHealth());
    // (vanilla also faces a new living entity a random way; the subclasses place their own)
    yHeadRot_ = yRot;
}

EntityDimensions LivingEntity::dimensionsFor(int pose) const {
    if (pose == gen::pose::SLEEPING) {
        const auto& s = gen::kLivingSleeping;
        return {s.width, s.height, s.eyeHeight, s.fixed};
    }
    return Entity::dimensionsFor(pose);
}

void LivingEntity::setHealth(float health) { entityData.setFloat(d::DATA_HEALTH_ID, std::clamp(health, 0.0f, maxHealth())); }

void LivingEntity::setAbsorptionAmount(float amount) { internalSetAbsorptionAmount(std::clamp(amount, 0.0f, maxAbsorption())); }

// ---------------------------------------------------------------- sleeping

std::optional<BlockPos> LivingEntity::sleepingPos() const {
    const SED::Bytes& v = entityData.get(d::SLEEPING_POS_ID);
    ByteReader r(v);
    if (!r.readBool()) return std::nullopt;
    return BlockPos::fromLong(r.readLong());
}

void LivingEntity::setSleepingPos(BlockPos pos) { entityData.set(d::SLEEPING_POS_ID, SED::optionalBlockPos(pos)); }

void LivingEntity::clearSleepingPos() { entityData.set(d::SLEEPING_POS_ID, SED::optionalBlockPos(std::nullopt)); }

// ---------------------------------------------------------------- mob effects

void LivingEntity::addEffectModifiers(const MobEffectInstance& effect) {
    // MobEffect.addAttributeModifiers: permanent (saved) modifiers, amount * (amplifier + 1).
    for (const auto& m : gen::kEffectModifiers[effect.effect]) {
        if (AttributeInstance* i = attributes_.instance(m.attribute)) {
            i->removeModifier(m.id);
            i->addPermanentModifier({std::string(m.id), m.amount * (effect.amplifier + 1), m.operation});
        }
    }
}

void LivingEntity::removeEffectModifiers(int effect) {
    for (const auto& m : gen::kEffectModifiers[effect])
        if (AttributeInstance* i = attributes_.instance(m.attribute)) i->removeModifier(m.id);
}

bool LivingEntity::canBeAffected(const MobEffectInstance& newEffect) const {
    std::string_view type = entityType().name;
    if (registries::hasTag("minecraft:entity_type", type, "minecraft:immune_to_infested")) {
        if (newEffect.effect == gen::mob_effect::INFESTED) return false;
    } else if (registries::hasTag("minecraft:entity_type", type, "minecraft:immune_to_oozing")) {
        if (newEffect.effect == gen::mob_effect::OOZING) return false;
    } else if (registries::hasTag("minecraft:entity_type", type, "minecraft:ignores_poison_and_regen") &&
               (newEffect.effect == gen::mob_effect::REGENERATION || newEffect.effect == gen::mob_effect::POISON)) {
        return false;
    }
    return true;
}

bool LivingEntity::addEffect(MobEffectInstance newEffect, const Entity* source) {
    if (!canBeAffected(newEffect)) return false;
    int id = newEffect.effect, amplifier = newEffect.amplifier;
    bool changed = false;
    auto it = activeEffects_.find(id);
    if (it == activeEffects_.end()) {
        auto [inserted, _] = activeEffects_.emplace(id, std::move(newEffect));
        effectsVersion_++;
        onEffectAdded(inserted->second, source);
        changed = true;
        mob_effects::onEffectAdded(*this, id, amplifier);
    } else if (it->second.update(newEffect)) {
        onEffectUpdated(it->second, true, source);
        changed = true;
    }
    mob_effects::onEffectStarted(*this, id, amplifier); // (newEffect.onEffectStarted: what was given, kept or not)
    return changed;
}

void LivingEntity::forceAddEffect(MobEffectInstance newEffect, const Entity* source) {
    if (!canBeAffected(newEffect)) return;
    effectsVersion_++;
    int id = newEffect.effect;
    bool had = activeEffects_.contains(id);
    activeEffects_.insert_or_assign(id, std::move(newEffect));
    if (!had) onEffectAdded(activeEffects_.at(id), source);
    else onEffectUpdated(activeEffects_.at(id), true, source);
}

bool LivingEntity::removeEffect(int effect) {
    auto it = activeEffects_.find(effect);
    if (it == activeEffects_.end()) return false;
    MobEffectInstance removed = std::move(it->second);
    activeEffects_.erase(it);
    effectsVersion_++;
    onEffectsRemoved({removed});
    return true;
}

bool LivingEntity::removeAllEffects() {
    if (activeEffects_.empty()) return false;
    std::vector<MobEffectInstance> removed;
    for (auto& [id, e] : activeEffects_) removed.push_back(std::move(e));
    activeEffects_.clear();
    effectsVersion_++;
    onEffectsRemoved(removed);
    return true;
}

void LivingEntity::onEffectAdded(const MobEffectInstance& effect, const Entity* /*source*/) {
    effectsDirty_ = true;
    addEffectModifiers(effect);
    // (sendEffectToPassengers: TODO with riding)
}

void LivingEntity::onEffectUpdated(const MobEffectInstance& effect, bool doRefreshAttributes, const Entity* /*source*/) {
    effectsDirty_ = true;
    if (doRefreshAttributes) {
        removeEffectModifiers(effect.effect);
        addEffectModifiers(effect);
        refreshDirtyAttributes();
    }
}

void LivingEntity::onEffectsRemoved(const std::vector<MobEffectInstance>& effects) {
    effectsDirty_ = true;
    for (const auto& e : effects) removeEffectModifiers(e.effect);
    refreshDirtyAttributes();
}

void LivingEntity::tickEffects(ServerLevel& level) {
    for (auto it = activeEffects_.begin(); it != activeEffects_.end();) {
        MobEffectInstance& effect = it->second;
        // MobEffectInstance.tickServer
        bool keep = effect.hasRemainingDuration();
        if (keep) {
            int tick = effect.isInfiniteDuration() ? tickCount : effect.duration;
            if (mob_effects::shouldApplyEffectTickThisTick(effect.effect, tick, effect.amplifier)) {
                int version = effectsVersion_;
                keep = mob_effects::applyEffectTick(level, *this, effect.effect, effect.amplifier);
                // Hurting can change the effects (a totem clears them): vanilla's iterator then
                // throws ConcurrentModificationException, which ends this tick's loop.
                if (effectsVersion_ != version) return;
            }
        }
        if (keep) {
            effect.tickDownDuration();
            if (effect.downgradeToHiddenEffect()) onEffectUpdated(effect, true, nullptr);
            keep = effect.hasRemainingDuration();
        }
        if (!keep) {
            MobEffectInstance removed = std::move(effect);
            it = activeEffects_.erase(it);
            onEffectsRemoved({removed});
            continue;
        }
        if (effect.duration % 600 == 0) onEffectUpdated(effect, false, nullptr);
        ++it;
    }
}

void LivingEntity::updateDataBeforeSync() {
    Entity::updateDataBeforeSync();
    if (!effectsDirty_) return; // updateDirtyEffects
    updateInvisibilityStatus();
    bool glowing = hasEffect(gen::mob_effect::GLOWING); // updateGlowingStatus (no "Glowing" tag yet)
    if (getSharedFlag(6) != glowing) setSharedFlag(6, glowing);
    effectsDirty_ = false;
}

void LivingEntity::updateInvisibilityStatus() {
    if (activeEffects_.empty()) {
        entityData.set(d::DATA_EFFECT_PARTICLES, particleList({})); // removeEffectParticles
        setInvisible(false);
    } else {
        setInvisible(hasEffect(gen::mob_effect::INVISIBILITY));
        updateSynchronizedMobEffectParticles();
    }
}

void LivingEntity::updateSynchronizedMobEffectParticles() {
    std::vector<const MobEffectInstance*> visible;
    bool allAmbient = true, anyColored = false;
    for (const auto& [id, e] : activeEffects_) {
        if (!e.visible) continue;
        visible.push_back(&e);
        allAmbient = allAmbient && e.ambient;
        anyColored = anyColored || gen::kEffectParticles[id][e.ambient ? 1 : 0].hasColor;
    }
    // A ColorParticleOption has no equals(), so a list with one is always a change in vanilla.
    entityData.set(d::DATA_EFFECT_PARTICLES, particleList(visible), anyColored);
    entityData.setBool(d::DATA_EFFECT_AMBIENCE_ID, allAmbient);
}

void LivingEntity::refreshDirtyAttributes() {
    auto changed = std::exchange(attributes_.attributesToUpdate(), {});
    for (AttributeInstance* i : changed) onAttributeUpdated(i->attribute());
}

void LivingEntity::onAttributeUpdated(int attribute) {
    if (attribute == gen::attribute::MAX_HEALTH) {
        if (health() > maxHealth()) setHealth(maxHealth());
    } else if (attribute == gen::attribute::MAX_ABSORPTION) {
        if (absorptionAmount() > maxAbsorption()) setAbsorptionAmount(maxAbsorption());
    }
    // TODO: SCALE (refreshDimensions with scaled sizes) and WAYPOINT_TRANSMIT_RANGE (waypoints).
}

// ---------------------------------------------------------------- equipment

void LivingEntity::forEachItemModifier(const ItemStack& stack, EquipmentSlot slot, const std::function<void(int, attributes::Modifier)>& f) {
    // The attribute_modifiers component (patched, or the item's default)...
    static const auto kComponent = registries::id("minecraft:data_component_type", "minecraft:attribute_modifiers");
    bool removed = false;
    for (const auto& c : stack.components)
        if (c.removed && kComponent == c.type) removed = true;
    if (auto patched = items::componentValue(stack, "minecraft:attribute_modifiers")) {
        try {
            for (const auto& e : codec::listItems(*patched)) {
                const nbt::Compound* m = e.asCompound();
                if (!m || !attributes::slotGroupMatches(m->getString("slot", "any"), slot)) continue;
                auto attribute = attributes::byName(m->getString("type"));
                if (!attribute) continue;
                f(*attribute, {m->getString("id"), m->getDouble("amount"), attributes::operationByName(m->getString("operation"))});
            }
        } catch (const std::exception&) {
        }
    } else if (!removed) {
        for (const auto& m : stack.info().attributes)
            if (attributes::slotGroupMatches(m.slot, slot)) f(m.attribute, {std::string(m.id), m.amount, m.operation});
    }
    // ...and the enchantments' attribute effects (EnchantmentHelper.forEachModifier).
    enchantments::forEachModifier(stack, slot, [&](std::string_view attr, std::string id, double amount, int op) {
        if (auto attribute = attributes::byName(attr)) f(*attribute, {std::move(id), amount, op});
    });
}

void LivingEntity::detectEquipmentUpdates(ServerLevel& level) {
    // collectEquipmentChanges
    std::vector<EquipmentSlot> changed;
    for (EquipmentSlot slot : kEquipmentSlots) {
        const ItemStack& previous = lastEquipmentItems_[static_cast<int>(slot)];
        ItemStack& current = itemBySlot(slot);
        if (ItemStack::matches(current, previous)) continue; // equipmentHasChanged
        changed.push_back(slot);
        if (!previous.isEmpty()) { // stopLocationBasedEffects
            forEachItemModifier(previous, slot, [&](int attribute, attributes::Modifier m) {
                if (AttributeInstance* i = attributes_.instance(attribute)) i->removeModifier(m.id);
            });
            // TODO: EnchantmentHelper.stopLocationBasedEffects
        }
    }
    if (changed.empty()) return;
    for (EquipmentSlot slot : changed) {
        ItemStack& current = itemBySlot(slot);
        bool broken = items::maxDamage(current) > 0 && items::damage(current) >= items::maxDamage(current);
        if (current.isEmpty() || broken) continue;
        forEachItemModifier(current, slot, [&](int attribute, attributes::Modifier m) {
            if (AttributeInstance* i = attributes_.instance(attribute)) {
                i->removeModifier(m.id);
                i->addTransientModifier(std::move(m));
            }
        });
        // TODO: EnchantmentHelper.runLocationChangedEffects
    }
    // handleHandSwap: main hand and offhand swapped places is an entity event, not new equipment.
    auto has = [&](EquipmentSlot s) { return std::find(changed.begin(), changed.end(), s) != changed.end(); };
    if (has(EquipmentSlot::MainHand) && has(EquipmentSlot::OffHand) &&
        ItemStack::matches(itemBySlot(EquipmentSlot::MainHand), lastEquipmentItems_[static_cast<int>(EquipmentSlot::OffHand)]) &&
        ItemStack::matches(itemBySlot(EquipmentSlot::OffHand), lastEquipmentItems_[static_cast<int>(EquipmentSlot::MainHand)])) {
        Packet event(packets::play_cb::ENTITY_EVENT);
        event.writeInt(id());
        event.writeByte(55); // SWAP_HANDS
        level.sendToTrackingPlayers(*this, event);
        std::erase(changed, EquipmentSlot::MainHand);
        std::erase(changed, EquipmentSlot::OffHand);
        lastEquipmentItems_[static_cast<int>(EquipmentSlot::MainHand)] = itemBySlot(EquipmentSlot::MainHand);
        lastEquipmentItems_[static_cast<int>(EquipmentSlot::OffHand)] = itemBySlot(EquipmentSlot::OffHand);
    }
    if (changed.empty()) return;
    // handleEquipmentChanges -> ClientboundSetEquipmentPacket to the players that see it
    Packet packet(packets::play_cb::SET_EQUIPMENT);
    packet.writeVarInt(id());
    for (size_t i = 0; i < changed.size(); i++) {
        EquipmentSlot slot = changed[i];
        ItemStack& item = itemBySlot(slot);
        lastEquipmentItems_[static_cast<int>(slot)] = item;
        int s = static_cast<int>(slot);
        packet.writeByte(static_cast<uint8_t>(i + 1 < changed.size() ? (s | 0x80) : s));
        item.write(packet);
    }
    level.sendToTrackingPlayers(*this, packet);
}

// ---------------------------------------------------------------- using items

bool LivingEntity::isUsingItem() const { return (entityData.getByte(d::DATA_LIVING_ENTITY_FLAGS) & 1) != 0; }
int LivingEntity::usedItemHand() const { return (entityData.getByte(d::DATA_LIVING_ENTITY_FLAGS) & 2) != 0 ? 1 : 0; }

void LivingEntity::setLivingEntityFlag(int flag, bool value) {
    int flags = entityData.getByte(d::DATA_LIVING_ENTITY_FLAGS);
    entityData.setByte(d::DATA_LIVING_ENTITY_FLAGS, static_cast<int8_t>(value ? flags | flag : flags & ~flag));
}

void LivingEntity::startUsingItem(ServerLevel& level, int hand) {
    ItemStack& stack = itemInHand(hand);
    if (stack.isEmpty() || isUsingItem()) return;
    useItem_ = stack;
    useItemRemaining_ = items::useDuration(stack);
    // updatePlayersWithNewEquipment: the others are told what's in that hand (again)
    Packet packet(packets::play_cb::SET_EQUIPMENT);
    packet.writeVarInt(id());
    packet.writeByte(static_cast<uint8_t>(hand == 1 ? EquipmentSlot::OffHand : EquipmentSlot::MainHand));
    useItem_.write(packet);
    level.sendToTrackingPlayers(*this, packet);
    setLivingEntityFlag(1, true);
    setLivingEntityFlag(2, hand == 1);
    // (causeUseVibration: game events aren't ported)
    if (items::hasComponent(useItem_, "minecraft:kinetic_weapon")) recentKineticEnemies_.emplace();
}

void LivingEntity::updatingUsingItem(ServerLevel& level) {
    if (!isUsingItem()) return;
    ItemStack& inHand = itemInHand(usedItemHand());
    if (!ItemStack::isSameItem(inHand, useItem_)) {
        stopUsingItem();
        return;
    }
    useItem_ = inHand;
    // updateUsingItem: ItemStack.onUseTick, then done when the time is up (not for items used on release)
    if (auto c = Consumable::of(useItem_); c && c->shouldEmitParticlesAndSounds(useItemRemaining_)) c->emitParticlesAndSounds(level, *this);
    if (items::hasComponent(useItem_, "minecraft:kinetic_weapon"))
        spear::kineticDamageEntities(level, useItem_, useItemRemaining_, *this, usedItemHand() == 1 ? EquipmentSlot::OffHand : EquipmentSlot::MainHand);
    if (--useItemRemaining_ == 0) completeUsingItem(level);
}

void LivingEntity::completeUsingItem(ServerLevel& level) {
    int hand = usedItemHand();
    ItemStack& inHand = itemInHand(hand);
    // (vanilla compares the stack objects: the one in hand was refreshed this tick)
    if (!ItemStack::matches(useItem_, inHand)) {
        releaseUsingItem(level);
        return;
    }
    if (useItem_.isEmpty() || !isUsingItem()) return;
    // ItemStack.finishUsingItem: Item.finishUsingItem (Consumable.onConsume), then the remainder
    ItemStack before = inHand;
    if (auto c = Consumable::of(inHand)) c->onConsume(level, *this, inHand);
    ItemStack result = items::afterUse(*this, inHand, before);
    itemInHand(hand) = result.isEmpty() ? ItemStack{} : std::move(result);
    stopUsingItem();
}

void LivingEntity::releaseUsingItem(ServerLevel& /*level*/) {
    // (Item.releaseUsing does nothing for the items that can be used so far)
    stopUsingItem();
}

void LivingEntity::stopUsingItem() {
    setLivingEntityFlag(1, false);
    useItem_ = {};
    useItemRemaining_ = 0;
    recentKineticEnemies_.reset();
}

// ---------------------------------------------------------------- spears

void LivingEntity::postPiercingAttack(ServerLevel& level) { enchantments::doPostPiercingAttackEffects(level, *this); }

items::AttackRange LivingEntity::attackRangeWith(const ItemStack& weapon) const {
    if (auto range = items::attackRange(weapon)) return *range;
    float interaction = static_cast<float>(attributeValue(gen::attribute::ENTITY_INTERACTION_RANGE)); // AttackRange.defaultFor
    return items::AttackRange{0.0f, interaction, 0.0f, interaction, 0.0f, 1.0f};
}

bool LivingEntity::wasRecentlyStabbed(ServerLevel& level, const Entity& target, int allowedTime) const {
    if (!recentKineticEnemies_) return false;
    auto it = recentKineticEnemies_->find(target.id());
    return it != recentKineticEnemies_->end() && level.gameTime() - it->second < allowedTime;
}

void LivingEntity::rememberStabbedEntity(ServerLevel& level, const Entity& target) {
    if (recentKineticEnemies_) (*recentKineticEnemies_)[target.id()] = level.gameTime();
}

// ---------------------------------------------------------------- swinging and blocking

int LivingEntity::modifiedSwingDuration(const items::SwingAnimation& animation) const {
    namespace fx = gen::mob_effect;
    const MobEffectInstance* haste = effect(fx::HASTE);
    const MobEffectInstance* conduit = effect(fx::CONDUIT_POWER);
    if (haste || conduit) // MobEffectUtil.hasDigSpeed / getDigSpeedAmplification
        return animation.duration - (1 + std::max(haste ? haste->amplifier : 0, conduit ? conduit->amplifier : 0));
    if (const MobEffectInstance* fatigue = effect(fx::MINING_FATIGUE)) return animation.duration + (1 + fatigue->amplifier) * 2;
    return animation.duration;
}

bool LivingEntity::swing(ServerLevel& level, int hand, const items::SwingAnimation& animation, bool sendToSwingingEntity) {
    // SwingState.startIfAble
    if (currentSwing_ && swingTicks_ <= currentSwing_->durationTicks / 2 && swingTicks_ > 0) return false;
    currentSwing_ = Swing{hand, animation.type, animation.duration, modifiedSwingDuration(animation)};
    swingTicks_ = 0;
    Packet packet(packets::play_cb::SWING_ANIMATION);
    packet.writeVarInt(id());
    packet.writeVarInt(hand);
    packet.writeVarInt(animation.type);
    packet.writeVarInt(animation.duration);
    if (sendToSwingingEntity) level.sendToTrackingPlayersAndSelf(*this, packet);
    else level.sendToTrackingPlayers(*this, packet);
    return true;
}

const ItemStack* LivingEntity::itemBlockingWith() const {
    if (!isUsingItem()) return nullptr;
    auto blocks = items::BlocksAttacks::of(useItem_);
    if (!blocks) return nullptr;
    int elapsed = items::useDuration(useItem_) - useItemRemaining_;
    return elapsed >= blocks->blockDelayTicks() ? &useItem_ : nullptr;
}

float LivingEntity::applyItemBlocking(ServerLevel& level, const DamageSource& source, float damage) {
    if (damage <= 0.0f) return 0.0f;
    const ItemStack* blockingWith = itemBlockingWith();
    if (!blockingWith) return 0.0f;
    auto blocks = items::BlocksAttacks::of(*blockingWith);
    if (!blocks || (blocks->bypassedBy && items::damageTypeSetContains(*blocks->bypassedBy, source))) return 0.0f;
    // TODO (6): arrows with piercing aren't blocked.
    double angle = static_cast<float>(std::numbers::pi);
    if (auto pos = source.sourcePosition()) {
        // calculateViewVector(0, yHeadRot), and the horizontal direction to the source
        float yRad = -yHeadRot_ * static_cast<float>(std::numbers::pi / 180.0);
        double vx = mth::sin(yRad), vz = mth::cos(yRad); // (* cos(0) = 1)
        double dx = pos->x - x, dz = pos->z - z;
        double len = std::sqrt(dx * dx + dz * dz);
        if (len < 1.0E-5f) dx = dz = 0.0; // Vec3.normalize
        else dx /= len, dz /= len;
        angle = std::acos(dx * vx + dz * vz);
    }
    float blocked = blocks->resolveBlockedDamage(source, damage, angle);
    blocks->hurtBlockingItem(level, *this, usedItemHand(), blocked);
    auto* attacker = dynamic_cast<LivingEntity*>(source.directEntity());
    if (blocked > 0.0f && !source.isTag("minecraft:is_projectile") && attacker) blockUsingItem(level, *attacker, source, damage, blocked >= damage);
    return blocked;
}

void LivingEntity::blockUsingItem(ServerLevel& level, LivingEntity& attacker, const DamageSource& source, float damage, bool fullyBlocked) {
    attacker.blockedByItem(level, *this, source, damage, fullyBlocked);
}

void LivingEntity::blockedByItem(ServerLevel& level, LivingEntity& defender, const DamageSource& /*source*/, float /*damage*/, bool fullyBlocked) {
    if (!fullyBlocked) defender.knockback(level, 0.5, defender.x - x, defender.z - z);
}

float LivingEntity::secondsToDisableBlocking() {
    ItemStack& weaponStack = weaponItem();
    auto w = items::weapon(weaponStack);
    // (vanilla compares the stacks themselves: the weapon must be what getActiveItem gives)
    return w && &weaponStack == &activeItem() ? w->disableBlockingForSeconds : 0.0f;
}

void LivingEntity::onEquipItem(ServerLevel& level, EquipmentSlot slot, const ItemStack& oldStack, const ItemStack& stack) {
    auto* player = dynamic_cast<ServerPlayer*>(this);
    if ((player && player->isSpectator()) || ItemStack::isSameItemSameComponents(oldStack, stack) || firstTick_) return;
    auto equippable = items::effectiveComponent(stack, "minecraft:equippable");
    const nbt::Compound* c = equippable ? equippable->asCompound() : nullptr;
    if (isSilent() || !c || equipmentSlotByName(c->getString("slot")) != slot) return; // (and GameEvent.EQUIP / UNEQUIP)
    SoundRef sound = c->contains("equip_sound") ? items::soundEventOf(*c->get("equip_sound"))
                                                : SoundRef{registries::id("minecraft:sound_event", "minecraft:item.armor.equip_generic").value_or(-1)};
    level.playSound(-1, x, y, z, sound, soundSource(), 1.0f, 1.0f); // playSeededSound(null, ...)
}

void LivingEntity::setItemSlot(ServerLevel& level, EquipmentSlot slot, ItemStack stack) {
    ItemStack old = std::exchange(itemBySlot(slot), stack);
    onEquipItem(level, slot, old, stack);
}

void LivingEntity::setLastHurtMob(const Entity& target) {
    lastHurtMob_ = dynamic_cast<const LivingEntity*>(&target) ? target.id() : -1;
    lastHurtMobTimestamp_ = tickCount;
}

std::vector<std::pair<EquipmentSlot, ItemStack>> LivingEntity::visibleEquipment() {
    std::vector<std::pair<EquipmentSlot, ItemStack>> out;
    for (EquipmentSlot slot : kEquipmentSlots)
        if (!itemBySlot(slot).isEmpty()) out.emplace_back(slot, itemBySlot(slot));
    return out;
}

// ---------------------------------------------------------------- ticking

void LivingEntity::livingBaseTick(ServerLevel& level) {
    // SwingState.tick
    if (currentSwing_ && swingTicks_++ > currentSwing_->durationTicks) currentSwing_.reset();
    // TODO: location-based enchantment effects (Frost Walker, Soul Speed).
    Entity::baseTick(level);
    if (isAlive()) {
        bool isPlayer = dynamic_cast<ServerPlayer*>(this) != nullptr;
        if (isInWall(level)) hurt(level, damage_sources::inWall(), 1.0f);
        // (no world border yet: outOfBorder)
        BlockPos eye{static_cast<int>(std::floor(x)), static_cast<int>(std::floor(eyeY())), static_cast<int>(std::floor(z))};
        if (isEyeInFluid(false) && blocks::blockOf(level.getBlockState(eye)) != gen::block::BUBBLE_COLUMN) {
            bool waterBreathing = hasEffect(gen::mob_effect::WATER_BREATHING) || hasEffect(gen::mob_effect::CONDUIT_POWER) ||
                                  hasEffect(gen::mob_effect::BREATH_OF_THE_NAUTILUS); // MobEffectUtil.hasWaterBreathing
            bool canDrown = !registries::hasTag("minecraft:entity_type", type(), "minecraft:can_breathe_under_water") && !waterBreathing &&
                            !(isPlayer && static_cast<ServerPlayer*>(this)->abilitiesInvulnerable());
            if (canDrown) {
                setAirSupply(decreaseAirSupply(level, airSupply()));
                if (airSupply() <= -20) { // shouldTakeDrowningDamage
                    setAirSupply(0);
                    broadcastEntityEvent(level, 67); // drowning bubbles
                    hurt(level, damage_sources::drown(), 2.0f);
                }
            } else if (airSupply() < kMaxAirSupply && (!hasEffect(gen::mob_effect::BREATH_OF_THE_NAUTILUS) || hasEffect(gen::mob_effect::WATER_BREATHING) ||
                                                        hasEffect(gen::mob_effect::CONDUIT_POWER))) { // shouldEffectsRefillAirsupply
                setAirSupply(std::min(airSupply() + 4, kMaxAirSupply));
            }
        } else if (airSupply() < kMaxAirSupply) {
            setAirSupply(std::min(airSupply() + 4, kMaxAirSupply)); // increaseAirSupply
        }
    }
    if (hurtTime > 0) hurtTime--;
    if (damageCooldownTime > 0 && !dynamic_cast<ServerPlayer*>(this)) damageCooldownTime--;
    if (isDeadOrDying()) tickDeath(level);
    if (lastHurtByPlayerMemoryTime_ > 0) lastHurtByPlayerMemoryTime_--;
    else lastHurtByPlayer_.reset();
    if (lastHurtByMob_ >= 0) {
        Entity* mob = level.getEntity(lastHurtByMob_);
        if (!mob || !mob->isAlive() || tickCount - lastHurtByMobTimestamp_ > 100) lastHurtByMob_ = -1;
    }
    tickEffects(level);
}

int LivingEntity::decreaseAirSupply(ServerLevel& level, int supply) {
    double oxygenBonus = attributeValue(gen::attribute::OXYGEN_BONUS); // (Respiration)
    attribute(gen::attribute::OXYGEN_BONUS); // (getAttribute creates the instance)
    return oxygenBonus > 0.0 && nextDouble(level.random()) >= 1.0 / (oxygenBonus + 1.0) ? supply : supply - 1;
}

bool LivingEntity::isInWall(ServerLevel& level) const {
    // Entity.isInWall: a suffocating block's collision shape at the eyes
    if (noPhysics) return false;
    double half = width() * 0.8f / 2.0;
    AABB eyeBox{x - half, eyeY() - 5.0E-7, z - half, x + half, eyeY() + 5.0E-7, z + half};
    for (int bx = static_cast<int>(std::floor(eyeBox.minX)); bx <= static_cast<int>(std::floor(eyeBox.maxX)); bx++)
        for (int by = static_cast<int>(std::floor(eyeBox.minY)); by <= static_cast<int>(std::floor(eyeBox.maxY)); by++)
            for (int bz = static_cast<int>(std::floor(eyeBox.minZ)); bz <= static_cast<int>(std::floor(eyeBox.maxZ)); bz++) {
                BlockStateId state = level.getBlockState(bx, by, bz);
                if (blocks::isAir(state) || !blocks::isSuffocating(state)) continue;
                for (const auto& b : gen::kShapes[gen::kStateShape[state]]) {
                    AABB box{bx + b.minX, by + b.minY, bz + b.minZ, bx + b.maxX, by + b.maxY, bz + b.maxZ};
                    if (box.intersects(eyeBox)) return true;
                }
            }
    return false;
}

void LivingEntity::livingTick(ServerLevel& level) {
    livingBaseTick(level); // (Entity.tick)
    updatingUsingItem(level);
    // TODO: arrow and stinger counts (with projectiles).
    detectEquipmentUpdates(level);
    if (tickCount % 20 == 0) combatTracker_.recheckStatus();
    if (isSleeping()) { // !checkBedExists
        BlockPos bed = *sleepingPos();
        if (!level.getChunkIfLoaded({bed.x >> 4, bed.z >> 4}) || !blocks::isInstance(blocks::blockOf(level.getBlockState(bed)), "BedBlock"))
            stopSleeping(level);
    }
    if (!removed) aiStep(level);
    if (impulseGraceTime_ > 0) impulseGraceTime_--;
}

void LivingEntity::removeFrost() {
    if (AttributeInstance* speed = attribute(gen::attribute::MOVEMENT_SPEED)) speed->removeModifier("minecraft:powder_snow");
}

void LivingEntity::onBelowWorld(ServerLevel& level) { hurt(level, damage_sources::fellOutOfWorld(), 4.0f); }

// ---------------------------------------------------------------- saving

void LivingEntity::saveLiving(nbt::Compound& tag) const {
    tag.put("Health", health());
    tag.put("HurtTime", static_cast<int16_t>(hurtTime));
    tag.put("DeathTime", static_cast<int16_t>(deathTime));
    tag.put("AbsorptionAmount", absorptionAmount());
    tag.put("attributes", attributes_.pack());
    tag.remove("active_effects");
    if (!activeEffects_.empty()) {
        nbt::List effects{nbt::TagType::Compound, {}};
        for (const auto& [id, e] : activeEffects_) effects.items.push_back(e.save());
        tag.put("active_effects", std::move(effects));
    }
    tag.put("FallFlying", nbt::byteTag(isFallFlying()));
    tag.put("current_impulse_context_reset_grace_time", impulseGraceTime_);
    tag.remove("current_explosion_impact_pos");
    if (currentImpulseImpactPos) {
        nbt::List pos{nbt::TagType::Double, {}};
        for (double v : {currentImpulseImpactPos->x, currentImpulseImpactPos->y, currentImpulseImpactPos->z}) pos.items.push_back(nbt::Tag(v));
        tag.put("current_explosion_impact_pos", std::move(pos));
    }
    tag.remove("sleeping_pos");
    if (auto pos = sleepingPos()) tag.put("sleeping_pos", std::vector<int32_t>{pos->x, pos->y, pos->z});
    // TODO: Brain, last_hurt_by_*, equipment (players keep theirs in the inventory), locator_bar_icon.
}

void LivingEntity::loadLiving(const nbt::Compound& tag) {
    internalSetAbsorptionAmount(tag.contains("AbsorptionAmount") ? static_cast<float>(tag.getDouble("AbsorptionAmount")) : 0.0f);
    if (const nbt::List* attrs = tag.getList("attributes")) attributes_.apply(*attrs);
    activeEffects_.clear();
    if (const nbt::List* effects = tag.getList("active_effects")) {
        for (const auto& e : effects->items) {
            const nbt::Compound* c = e.asCompound();
            if (!c) continue;
            if (auto effect = MobEffectInstance::load(*c)) {
                int id = effect->effect;
                activeEffects_.insert_or_assign(id, std::move(*effect));
                effectsDirty_ = true;
            }
        }
    }
    setHealth(tag.contains("Health") ? static_cast<float>(tag.getDouble("Health")) : maxHealth());
    hurtTime = tag.getInt("HurtTime");
    deathTime = tag.getInt("DeathTime");
    setSharedFlag(7, tag.getBool("FallFlying"));
    impulseGraceTime_ = tag.getInt("current_impulse_context_reset_grace_time");
    currentImpulseImpactPos.reset();
    if (const nbt::List* pos = tag.getList("current_explosion_impact_pos"); pos && pos->items.size() == 3) {
        auto d = [&](int i) { return pos->items[i].asDouble(); };
        currentImpulseImpactPos = Vec3{d(0), d(1), d(2)};
    }
    const std::vector<int32_t>* sleeping = tag.getIntArray("sleeping_pos");
    if (sleeping && sleeping->size() == 3) {
        setSleepingPos({(*sleeping)[0], (*sleeping)[1], (*sleeping)[2]});
        setPose(gen::pose::SLEEPING);
        // (vanilla puts it back on the bed, or gets it up, once it ticked)
    } else {
        clearSleepingPos();
    }
}

} // namespace mc

// ---------------------------------------------------------------- damage

namespace mc {

namespace {

// LivingEntity.entityEventForEquipmentBreak
int8_t breakEvent(EquipmentSlot slot) {
    switch (slot) {
    case EquipmentSlot::MainHand: return 47;
    case EquipmentSlot::OffHand: return 48;
    case EquipmentSlot::Head: return 49;
    case EquipmentSlot::Chest: return 50;
    case EquipmentSlot::Feet: return 52;
    case EquipmentSlot::Legs: return 51;
    }
    return 47;
}
} // namespace

bool LivingEntity::isInvulnerableTo(ServerLevel& level, const DamageSource& source) const {
    return isInvulnerableToBase(source) || enchantments::isImmuneToDamage(level, const_cast<LivingEntity&>(*this), source);
}

void LivingEntity::heal(float amount) {
    float h = health();
    if (h > 0.0f) setHealth(h + amount);
}

void LivingEntity::hurtAndBreak(ServerLevel& level, ItemStack& stack, int amount, EquipmentSlot slot) {
    if (stack.isEmpty() || hasInfiniteMaterials() || amount <= 0) return;
    int max = items::maxDamage(stack);
    if (max <= 0 || items::findComponent(stack, "minecraft:unbreakable")) return; // isDamageableItem
    int applied = enchantments::processDurabilityChange(level, stack, amount);
    if (applied <= 0) return;
    int damage = items::damage(stack) + applied;
    if (damage >= max) {
        stack.count--; // shrink(1), then onEquippedItemBroken
        if (stack.count <= 0) stack = {};
        broadcastEntityEvent(level, breakEvent(slot));
    } else {
        items::setDamage(stack, damage);
    }
}

void LivingEntity::doHurtEquipment(ServerLevel& level, const DamageSource& source, float amount, std::initializer_list<EquipmentSlot> slots) {
    if (amount <= 0.0f) return;
    int durabilityDamage = static_cast<int>(std::max(1.0f, amount / 4.0f));
    for (EquipmentSlot slot : slots) {
        ItemStack& stack = itemBySlot(slot);
        if (stack.isEmpty()) continue;
        auto equippable = items::effectiveComponent(stack, "minecraft:equippable");
        const nbt::Compound* e = equippable ? equippable->asCompound() : nullptr;
        if (!e || !e->getBool("damage_on_hurt", true)) continue;
        // ItemStack.canBeHurtBy: unless damage_resistant lists the damage type
        bool resists = false;
        if (auto resistant = items::effectiveComponent(stack, "minecraft:damage_resistant"); resistant && resistant->asCompound()) {
            if (const nbt::Tag* types = resistant->asCompound()->get("types")) {
                auto matches = [&](std::string_view ref) { return ref.starts_with('#') ? source.isTag(ref.substr(1)) : source.is(ref); };
                if (const std::string* one = types->asString()) resists = matches(*one);
                else if (const nbt::List* list = types->asList())
                    for (const auto& t : list->items)
                        if (const std::string* ref = t.asString(); ref && matches(*ref)) resists = true;
            }
        }
        if (!resists) hurtAndBreak(level, stack, durabilityDamage, slot);
    }
}

float LivingEntity::damageAfterArmorAbsorb(ServerLevel& level, const DamageSource& source, float damage) {
    if (source.isTag("minecraft:bypasses_armor")) return damage;
    hurtArmor(level, source, damage);
    // CombatRules.getDamageAfterAbsorb
    float totalArmor = static_cast<float>(armorValue()), armorToughness = static_cast<float>(attributeValue(gen::attribute::ARMOR_TOUGHNESS));
    float toughness = 2.0f + armorToughness / 4.0f;
    float realArmor = std::clamp(totalArmor - damage / toughness, totalArmor * 0.2f, 20.0f);
    float armorFraction = realArmor / 25.0f;
    // the attacker's weapon (DamageSource.getWeaponItem: the direct entity's) may lessen it: Breach
    if (auto* weaponHolder = dynamic_cast<LivingEntity*>(source.directEntity())) // (TODO (6): projectiles' weapons)
        armorFraction = std::clamp(enchantments::modifyArmorEffectiveness(level, weaponHolder->weaponItem(), *this, source, armorFraction), 0.0f, 1.0f);
    return damage * (1.0f - armorFraction);
}

float LivingEntity::damageAfterMagicAbsorb(ServerLevel& level, const DamageSource& source, float damage) {
    if (source.isTag("minecraft:bypasses_effects")) return damage;
    if (const MobEffectInstance* resistance = effect(gen::mob_effect::RESISTANCE); resistance && !source.isTag("minecraft:bypasses_resistance")) {
        int absorb = 25 - (resistance->amplifier + 1) * 5;
        damage = std::max(damage * absorb / 25.0f, 0.0f);
    }
    if (damage <= 0.0f) return 0.0f;
    if (source.isTag("minecraft:bypasses_enchantments")) return damage;
    float enchantmentArmor = enchantments::getDamageProtection(level, *this, source);
    if (enchantmentArmor > 0.0f) damage = damage * (1.0f - std::clamp(enchantmentArmor, 0.0f, 20.0f) / 25.0f); // getDamageAfterMagicAbsorb
    return damage;
}

void LivingEntity::actuallyHurt(ServerLevel& level, const DamageSource& source, float damage) {
    if (isInvulnerableTo(level, source)) return;
    damage = damageAfterArmorAbsorb(level, source, damage);
    damage = damageAfterMagicAbsorb(level, source, damage);
    float afterAbsorption = std::max(damage - absorptionAmount(), 0.0f);
    setAbsorptionAmount(absorptionAmount() - (damage - afterAbsorption));
    if (afterAbsorption != 0.0f) {
        combatTracker_.recordDamage(level, source, afterAbsorption);
        setHealth(health() - afterAbsorption);
        setAbsorptionAmount(absorptionAmount() - afterAbsorption); // (vanilla does this too)
    }
}

bool LivingEntity::hurt(ServerLevel& level, const DamageSource& source, float damage) {
    if (isInvulnerableTo(level, source) || isDeadOrDying()) return false;
    if (source.isTag("minecraft:is_fire") && hasEffect(gen::mob_effect::FIRE_RESISTANCE)) return false;
    if (isSleeping()) stopSleeping(level);
    noActionTime = 0;
    if (damage < 0.0f) damage = 0.0f;
    ItemStack itemInUse = useItem_; // (blocking may stop the use)
    float damageBlocked = applyItemBlocking(level, source, damage);
    damage -= damageBlocked;
    bool blocked = damageBlocked > 0.0f;
    if (source.isTag("minecraft:is_freezing") && registries::hasTag("minecraft:entity_type", type(), "minecraft:freeze_hurts_extra_types")) damage *= 5.0f;
    if (source.isTag("minecraft:damages_helmet") && !itemBySlot(EquipmentSlot::Head).isEmpty()) {
        hurtHelmet(level, source, damage);
        damage *= 0.75f;
    }
    if (std::isnan(damage) || std::isinf(damage)) damage = std::numeric_limits<float>::max();
    bool tookFullDamage = true;
    if (damageCooldownTime > 10.0f && !source.isTag("minecraft:bypasses_cooldown")) {
        if (damage <= lastHurt) return false;
        actuallyHurt(level, source, damage - lastHurt);
        lastHurt = damage;
        tookFullDamage = false;
    } else {
        lastHurt = damage;
        damageCooldownTime = 20;
        actuallyHurt(level, source, damage);
        hurtDuration = 10;
        hurtTime = hurtDuration;
    }
    // resolveMobResponsibleForDamage / resolvePlayerResponsibleForDamage
    if (auto* living = dynamic_cast<LivingEntity*>(source.entity()); living && !source.isTag("minecraft:no_anger") &&
        !(source.is("minecraft:wind_charge") && registries::hasTag("minecraft:entity_type", type(), "minecraft:no_anger_from_wind_charge")))
        setLastHurtByMob(living);
    if (auto* player = dynamic_cast<ServerPlayer*>(source.entity())) setLastHurtByPlayer(player->profile().id, 100);
    // TODO: tamed wolves' owners
    if (tookFullDamage) {
        auto blocks = blocked ? items::BlocksAttacks::of(itemInUse) : std::nullopt;
        if (blocks) blocks->onBlocked(level, *this);
        else broadcastDamageEvent(level, source);
        if (!source.isTag("minecraft:no_impact") && (!blocked || damage > 0.0f)) syncVelocity = true; // markHurt
        bool fullyBlocked = blocked && damage <= 0.0f;
        if (!source.isTag("minecraft:no_knockback") && !fullyBlocked) dealDefaultKnockback(level, source, damage, blocked);
    }
    if (isDeadOrDying()) {
        if (!checkTotemDeathProtection(level, source)) {
            if (tookFullDamage) {
                makeSound(level, deathSound());
                playSecondaryHurtSound(level, source);
            }
            die(level, source);
        }
    } else if (tookFullDamage) {
        makeSound(level, hurtSound(source)); // playHurtSound
        playSecondaryHurtSound(level, source);
    }
    bool success = !blocked || damage > 0.0f;
    if (success) lastDamageStamp = static_cast<int64_t>(level.gameTime());
    // TODO (3c): MobEffectInstance.onMobHurt (oozing, infested, weaving)
    return success;
}

void LivingEntity::broadcastDamageEvent(ServerLevel& level, const DamageSource& source) {
    // Level.broadcastDamageEvent: ClientboundDamageEventPacket to the trackers and the entity
    Packet event(packets::play_cb::DAMAGE_EVENT);
    event.writeVarInt(id());
    event.writeVarInt(source.typeId()); // Holder<DamageType>
    event.writeVarInt(source.entity() ? source.entity()->id() + 1 : 0);
    event.writeVarInt(source.directEntity() ? source.directEntity()->id() + 1 : 0);
    event.writeBool(source.sourcePositionRaw().has_value());
    if (const auto& pos = source.sourcePositionRaw()) event.writeDouble(pos->x), event.writeDouble(pos->y), event.writeDouble(pos->z);
    level.sendToTrackingPlayersAndSelf(*this, event);
}

bool LivingEntity::randomTeleport(ServerLevel& level, double tx, double ty, double tz, bool showParticles,
                                  const std::function<bool(BlockStateId)>& invalid) {
    BlockPos pos{static_cast<int>(std::floor(tx)), static_cast<int>(std::floor(ty)), static_cast<int>(std::floor(tz))};
    if (!level.getChunkIfLoaded({pos.x >> 4, pos.z >> 4})) return false;
    double y = ty;
    while (pos.y > level.minY()) {
        pos.y--;
        BlockStateId state = level.getBlockState(pos);
        if (!blocks::stateHasTag(state, "minecraft:entities_can_teleport_to")) {
            y--;
            continue;
        }
        // checkPositionAndTeleport
        if (invalid(state)) return false;
        double w = width() / 2.0f;
        AABB box{tx - w, y, tz - w, tx + w, y + height(), tz + w};
        if (collides(level, box)) return false;
        auto cell = [](double v) { return static_cast<int>(std::floor(v)); };
        for (int bx = cell(box.minX); bx <= cell(box.maxX); bx++) // containsAnyLiquid, then findBlocksIn(box)
            for (int by = cell(box.minY); by <= cell(box.maxY); by++)
                for (int bz = cell(box.minZ); bz <= cell(box.maxZ); bz++)
                    if (!fluids::stateOf(level.getBlockState({bx, by, bz})).isEmpty()) return false;
        for (int bx = cell(box.minX); bx <= cell(box.maxX); bx++)
            for (int by = cell(box.minY); by <= cell(box.maxY); by++)
                for (int bz = cell(box.minZ); bz <= cell(box.maxZ); bz++)
                    if (invalid(level.getBlockState({bx, by, bz}))) return false;
        teleportTo(level, tx, y, tz);
        if (showParticles) broadcastEntityEvent(level, 46);
        return true;
    }
    return false;
}

void LivingEntity::dealDefaultKnockback(ServerLevel& level, const DamageSource& source, float /*damage*/, bool blocked) {
    double xd = 0.0, zd = 0.0;
    // TODO (6): projectiles' calculateHorizontalHurtKnockbackDirection
    if (auto pos = source.sourcePosition()) xd = pos->x - x, zd = pos->z - z;
    knockback(level, 0.4f, xd, zd);
    if (!blocked) indicateDamage(xd, zd);
}

void LivingEntity::knockback(ServerLevel& level, double power, double xd, double zd) {
    power *= 1.0 - attributeValue(gen::attribute::KNOCKBACK_RESISTANCE);
    if (power <= 0.0) return;
    needsSync = true;
    auto& r = level.random();
    while (xd * xd + zd * zd < 1.0E-5f) {
        xd = (nextDouble(r) - nextDouble(r)) * 0.01;
        zd = (nextDouble(r) - nextDouble(r)) * 0.01;
    }
    double len = std::sqrt(xd * xd + zd * zd); // new Vec3(xd, 0, zd).normalize().scale(power)
    double kx = len < 1.0E-5 ? 0.0 : xd / len * power, kz = len < 1.0E-5 ? 0.0 : zd / len * power;
    vx = vx / 2.0 - kx;
    vy = onGround ? std::min(0.4, vy / 2.0 + power) : vy;
    vz = vz / 2.0 - kz;
}

void LivingEntity::makeSound(ServerLevel& level, std::string_view sound) {
    if (!sound.empty()) playSound(level, sound, 1.0f, voicePitch(level)); // getSoundVolume
}

float LivingEntity::voicePitch(ServerLevel& level) const {
    auto& r = level.random();
    return (nextFloat(r) - nextFloat(r)) * 0.2f + 1.0f; // (babies: + 1.5)
}

void LivingEntity::playSecondaryHurtSound(ServerLevel& level, const DamageSource& source) {
    if (!source.is("minecraft:thorns")) return;
    static const int32_t kThorns = registries::id("minecraft:sound_event", "minecraft:enchant.thorns.hit").value_or(-1);
    level.playSound(-1, x, y, z, kThorns, dynamic_cast<ServerPlayer*>(this) ? 7 : 5 /* PLAYERS : HOSTILE */, 1.0f, 1.0f);
}

bool LivingEntity::checkTotemDeathProtection(ServerLevel& level, const DamageSource& source) {
    if (source.isTag("minecraft:bypasses_invulnerability")) return false;
    for (EquipmentSlot hand : {EquipmentSlot::MainHand, EquipmentSlot::OffHand}) {
        ItemStack& stack = itemBySlot(hand);
        auto protection = items::effectiveComponent(stack, "minecraft:death_protection");
        if (!protection) continue;
        stack.count--;
        if (stack.count <= 0) stack = {};
        setHealth(1.0f);
        // DeathProtection.applyEffects: its death_effects (ConsumeEffect list)
        if (const nbt::Compound* p = protection->asCompound())
            if (const nbt::List* effects = p->getList("death_effects")) applyConsumeEffects(level, *this, *effects);
        broadcastEntityEvent(level, 35);
        return true;
    }
    return false;
}

LivingEntity* LivingEntity::getKillCredit(ServerLevel& level) const {
    if (lastHurtByPlayer_) return level.getPlayerByUUID(*lastHurtByPlayer_);
    if (lastHurtByMob_ >= 0) return dynamic_cast<LivingEntity*>(level.getEntity(lastHurtByMob_));
    return nullptr;
}

void LivingEntity::die(ServerLevel& level, const DamageSource& source) {
    if (removed || dead_) return;
    // (killer.awardKillScore: scoreboards)
    if (isSleeping()) stopSleeping(level);
    stopUsingItem();
    dead_ = true; // handleKillingBlow
    // (sourceEntity.killedEntity is true for every entity that matters here)
    dropAllDeathLoot(level, source);
    broadcastEntityEvent(level, 3);
    setPose(gen::pose::DYING);
}

void LivingEntity::dropAllDeathLoot(ServerLevel& level, const DamageSource& source) {
    // TODO (5): loot tables (shouldDropLoot, dropFromLootTable, dropCustomDeathLoot) with mobs.
    dropEquipment(level);
    dropExperience(level, source.entity());
}

void LivingEntity::dropExperience(ServerLevel& level, Entity* /*killer*/) {
    bool drops = isAlwaysExperienceDropper() || (lastHurtByPlayerMemoryTime_ > 0 && level.gameRules().getBool(GameRules::MobDrops));
    if (!drops) return;
    // TODO: EnchantmentHelper.processMobExperience for the killer's weapon
    ExperienceOrb::award(level, x, y, z, baseExperienceReward(level));
}

void LivingEntity::triggerOnDeathMobEffects(ServerLevel& level) {
    auto effects = activeEffects_;
    for (const auto& [id, effect] : effects) mob_effects::onMobKilled(level, *this, id, effect.amplifier);
    activeEffects_.clear();
}

void LivingEntity::tickDeath(ServerLevel& level) {
    deathTime++;
    if (deathTime >= 20 && !removed) {
        broadcastEntityEvent(level, 60); // the poof
        triggerOnDeathMobEffects(level); // remove(KILLED)
        removeFromLevel(level);
    }
}

bool LivingEntity::causeFallDamage(ServerLevel& level, double fallDistance, float damageModifier, const DamageSource& source) {
    if (isIgnoringFallDamageFromCurrentImpulse()) { // only what's below where the impulse struck
        fallDistance = std::min(fallDistance, currentImpulseImpactPos->y - y);
        if (fallDistance <= 0.0) resetCurrentImpulseContext(); // (landed above it)
        else tryResetCurrentImpulseContext();
    }
    if (registries::hasTag("minecraft:entity_type", type(), "minecraft:fall_damage_immune")) return false;
    // calculateFallDamage
    double power = fallDistance + 1.0E-6 - attributeValue(gen::attribute::SAFE_FALL_DISTANCE);
    int dmg = static_cast<int>(std::floor(power * damageModifier * attributeValue(gen::attribute::FALL_DAMAGE_MULTIPLIER)));
    if (dmg <= 0) return false;
    resetCurrentImpulseContext();
    FallSounds sounds = fallSounds();
    playSound(level, dmg > 4 ? sounds.big : sounds.small, 1.0f, 1.0f);
    // playBlockFallSound
    if (!isSilent()) {
        BlockStateId below = level.getBlockState(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y - 0.2f)), static_cast<int>(std::floor(z)));
        if (!blocks::isAir(below)) {
            const auto& b = blocks::behaviour(blocks::blockOf(below));
            playSound(level, b.fallSound, b.soundVolume * 0.5f, b.soundPitch * 0.75f);
        }
    }
    hurt(level, source, static_cast<float>(dmg));
    return true;
}

void LivingEntity::checkFallDamage(ServerLevel& level, double ya, bool onGround, BlockStateId onState, BlockPos pos) {
    if (!isInWater()) updateFluidInteraction(level);
    if (onGround && fallDistance > 0.0) {
        // (onChangedBlock: location-based enchantments) and the landing particles
        double power = std::max(0.0, std::floor(fallDistance + 1.0E-6 - attributeValue(gen::attribute::SAFE_FALL_DISTANCE)));
        if (power > 0.0 && !blocks::isAir(onState)) {
            double px = x, pz = z;
            BlockPos entityPos{static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z))};
            if (pos.x != entityPos.x || pos.z != entityPos.z) {
                double xDiff = x - pos.x - 0.5, zDiff = z - pos.z - 0.5;
                double maxDiff = std::max(std::abs(xDiff), std::abs(zDiff));
                px = pos.x + 0.5 + xDiff / maxDiff * 0.5;
                pz = pos.z + 0.5 + zDiff / maxDiff * 0.5;
            }
            double scale = std::min(0.2f + power / 15.0, 2.5);
            int particles = static_cast<int>(150.0 * scale);
            ByteWriter options; // BlockParticleOption: the block state
            options.writeVarInt(static_cast<int32_t>(onState));
            level.sendParticles("minecraft:block", px, y, pz, particles, 0.0f, 0.0f, 0.0f, 0.15f, std::move(options.data()));
        }
    }
    Entity::checkFallDamage(level, ya, onGround, onState, pos);
    if (onGround) lastClimbablePos_.reset();
}

bool LivingEntity::onClimbable(ServerLevel& level) {
    BlockPos pos{static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z))};
    BlockStateId state = level.getBlockState(pos); // getInBlockState
    if (isFallFlying() && blocks::stateHasTag(state, "minecraft:can_glide_through")) return false;
    bool climbable = blocks::stateHasTag(state, "minecraft:climbable");
    if (!climbable && blocks::isInstance(blocks::blockOf(state), "TrapDoorBlock") && blocks::getBool(state, "open")) {
        // trapdoorUsableAsLadder: a ladder under it, facing the same way
        BlockStateId below = level.getBlockState(pos.below());
        climbable = blocks::blockOf(below) == gen::block::LADDER && blocks::getValue(below, "facing") == blocks::getValue(state, "facing");
    }
    if (climbable) lastClimbablePos_ = pos;
    return climbable;
}

void LivingEntity::stopSleeping(ServerLevel& level) {
    if (auto bed = sleepingPos(); bed && level.getChunkIfLoaded({bed->x >> 4, bed->z >> 4})) {
        BlockStateId state = level.getBlockState(*bed);
        if (blocks::isInstance(blocks::blockOf(state), "BedBlock")) {
            Direction facing = direction::byName(blocks::getValue(state, "facing").value_or("north"));
            level.setBlock(*bed, blocks::setBool(state, "occupied", false));
            auto standUp = dismount::bedStandUpPosition(level, *bed, facing, yRot);
            Vec3 at = standUp ? *standUp : Vec3{bed->x + 0.5, bed->y + 1.1, bed->z + 0.5};
            double lx = bed->x + 0.5 - at.x, ly = bed->y - at.y, lz = bed->z + 0.5 - at.z;
            double len = std::sqrt(lx * lx + ly * ly + lz * lz);
            float yaw = static_cast<float>(std::atan2(lz / len, lx / len) * 57.2957763671875 - 90.0);
            yaw = std::fmod(yaw, 360.0f); // Mth.wrapDegrees
            if (yaw >= 180.0f) yaw -= 360.0f;
            if (yaw < -180.0f) yaw += 360.0f;
            x = at.x, y = at.y, z = at.z;
            yRot = yaw;
            xRot = 0.0f;
        }
    }
    setPose(gen::pose::STANDING);
    clearSleepingPos();
}

} // namespace mc
