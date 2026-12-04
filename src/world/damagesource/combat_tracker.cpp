#include "world/damagesource/combat_tracker.hpp"

#include <limits>

#include "core/registries.hpp"
#include "server/level/server_player.hpp"
#include "world/item/item_logic.hpp"
#include "generated/blocks.hpp"
#include "world/level/block/block_state.hpp"

namespace mc {

namespace {
namespace bs = blocks;

// FallLocation.getCurrentFallLocation
std::optional<std::string> currentFallLocation(ServerLevel& level, const LivingEntity& mob) {
    if (auto pos = mob.lastClimbablePos()) { // FallLocation.blockToFallLocation
        namespace b = gen::block;
        uint32_t block = bs::blockOf(level.getBlockState(*pos));
        if (block == b::LADDER || bs::hasTag(block, "minecraft:trapdoors")) return "ladder";
        if (block == b::VINE) return "vines";
        if (block == b::WEEPING_VINES || block == b::WEEPING_VINES_PLANT) return "weeping_vines";
        if (block == b::TWISTING_VINES || block == b::TWISTING_VINES_PLANT) return "twisting_vines";
        return block == b::SCAFFOLDING ? "scaffolding" : "other_climbable";
    }
    if (mob.isInWater()) return "water";
    return std::nullopt;
}

} // namespace

bool CombatTracker::Entry::is(std::string_view tag) const {
    return registries::hasTag("minecraft:damage_type", damageType(type).name, tag);
}

void CombatTracker::recordDamage(ServerLevel& level, const DamageSource& source, float damage) {
    recheckStatus();
    Entry e{source.typeId(), damage, currentFallLocation(level, mob_), static_cast<float>(mob_.fallDistance)};
    if (Entity* causing = source.entity()) {
        e.causingId = causing->id();
        e.causingName = causing->displayName();
        if (auto* living = dynamic_cast<LivingEntity*>(causing)) {
            const ItemStack& held = living->mainHandItem();
            if (!held.isEmpty() && items::componentValue(held, "minecraft:custom_name")) e.causingItem = items::displayName(held);
        }
    }
    if (Entity* direct = source.directEntity()) {
        e.directId = direct->id();
        e.directName = direct->displayName();
    }
    entries_.push_back(std::move(e));
    lastDamageTime_ = mob_.tickCount;
    takingDamage_ = true;
    if (!inCombat_ && mob_.isAlive() && dynamic_cast<LivingEntity*>(source.entity())) { // shouldEnterCombat
        inCombat_ = true;
        combatStartTime_ = mob_.tickCount;
        combatEndTime_ = combatStartTime_;
        mob_.onEnterCombat();
    }
}

Component CombatTracker::getFallMessage(const Entry& knockOff, const Entry& killingBlow) const {
    if (!knockOff.is("minecraft:is_fall") && !knockOff.is("minecraft:always_most_significant_fall")) {
        // getMessageForAssistedFall: with the attacker's named weapon, if it held one
        auto assisted = [&](const Component& attacker, const std::optional<Component>& item, const char* withItem, const char* without) {
            return item ? Component::translatable(withItem, {mob_.displayName(), attacker, *item})
                        : Component::translatable(without, {mob_.displayName(), attacker});
        };
        if (knockOff.causingName && knockOff.causingId != killingBlow.causingId)
            return assisted(*knockOff.causingName, knockOff.causingItem, "death.fell.assist.item", "death.fell.assist");
        if (killingBlow.causingName)
            return assisted(*killingBlow.causingName, killingBlow.causingItem, "death.fell.finish.item", "death.fell.finish");
        return Component::translatable("death.fell.killer", {mob_.displayName()});
    }
    return Component::translatable("death.fell.accident." + knockOff.fallLocation.value_or("generic"), {mob_.displayName()});
}

Component CombatTracker::localizedDeathMessage(ServerLevel& level, const Entry& killingBlow) const {
    // DamageSource.getLocalizedDeathMessage
    std::string deathMsg = "death.attack." + damageType(killingBlow.type).msgId;
    if (!killingBlow.causingName && !killingBlow.directName) {
        if (LivingEntity* credit = mob_.getKillCredit(level))
            return Component::translatable(deathMsg + ".player", {mob_.displayName(), credit->displayName()});
        return Component::translatable(deathMsg, {mob_.displayName()});
    }
    const Component& name = killingBlow.causingName ? *killingBlow.causingName : *killingBlow.directName;
    if (killingBlow.causingItem) return Component::translatable(deathMsg + ".item", {mob_.displayName(), name, *killingBlow.causingItem});
    return Component::translatable(deathMsg, {mob_.displayName(), name});
}

Component CombatTracker::getDeathMessage(ServerLevel& level) const {
    if (entries_.empty()) return Component::translatable("death.attack.generic", {mob_.displayName()});
    const Entry& killingBlow = entries_.back();
    const Entry* knockOff = getMostSignificantFall();
    auto messageType = damageType(killingBlow.type).deathMessageType;
    if (messageType == DamageTypeInfo::DeathMessageType::FallVariants && knockOff) return getFallMessage(*knockOff, killingBlow);
    if (messageType == DamageTypeInfo::DeathMessageType::IntentionalGameDesign) {
        std::string deathMsg = "death.attack." + damageType(killingBlow.type).msgId;
        // [link], styled INTENTIONAL_GAME_DESIGN_STYLE
        Component link = Component::translatable(deathMsg + ".link");
        nbt::Compound click;
        click.put("action", std::string("open_url"));
        click.put("url", std::string("https://bugs.mojang.com/browse/MCPE-28723"));
        nbt::Compound hover;
        hover.put("action", std::string("show_text"));
        hover.put("value", Component::literal("MCPE-28723").toNbt());
        Component wrapped = Component::literal("[");
        wrapped.append(std::move(link));
        wrapped.append(Component::literal("]"));
        wrapped.clickEvent = std::move(click);
        wrapped.hoverEvent = std::move(hover);
        return Component::translatable(deathMsg + ".message", {mob_.displayName(), wrapped});
    }
    return localizedDeathMessage(level, killingBlow);
}

const CombatTracker::Entry* CombatTracker::getMostSignificantFall() const {
    const Entry* result = nullptr;
    const Entry* alternative = nullptr;
    float altDamage = 0.0f, bestFall = 0.0f;
    for (size_t i = 0; i < entries_.size(); i++) {
        const Entry& entry = entries_[i];
        bool isFakeFall = entry.is("minecraft:always_most_significant_fall");
        float fallDistance = isFakeFall ? std::numeric_limits<float>::max() : entry.fallDistance;
        if ((entry.is("minecraft:is_fall") || isFakeFall) && fallDistance > 0.0f && (!result || fallDistance > bestFall)) {
            result = i > 0 ? &entries_[i - 1] : &entry;
            bestFall = fallDistance;
        }
        if (entry.fallLocation && (!alternative || entry.damage > altDamage)) {
            alternative = &entry;
            altDamage = entry.damage;
        }
    }
    if (bestFall > 5.0f && result) return result;
    return altDamage > 5.0f && alternative ? alternative : nullptr;
}

int CombatTracker::getCombatDuration() const { return inCombat_ ? mob_.tickCount - combatStartTime_ : combatEndTime_ - combatStartTime_; }

void CombatTracker::recheckStatus() {
    int reset = inCombat_ ? 300 : 100;
    if (takingDamage_ && (!mob_.isAlive() || mob_.tickCount - lastDamageTime_ > reset)) {
        bool wasInCombat = inCombat_;
        takingDamage_ = false;
        inCombat_ = false;
        combatEndTime_ = mob_.tickCount;
        if (wasInCombat) mob_.onLeaveCombat();
        entries_.clear();
    }
}

} // namespace mc
