#pragma once

#include <optional>
#include <string>
#include <vector>

#include "network/chat/component.hpp"
#include "world/damagesource/damage_source.hpp"

namespace mc {

class LivingEntity;
class ServerLevel;

// Port of net.minecraft.world.damagesource.CombatTracker: the damage a living entity took
// recently, for its death message and the player combat packets.
//
// Entries keep what the death message needs of the source's entities (their names and whether
// the attacker held a named item) as of the hit, instead of the entities themselves.
class CombatTracker {
public:
    explicit CombatTracker(LivingEntity& mob) : mob_(mob) {}

    void recordDamage(ServerLevel& level, const DamageSource& source, float damage);
    Component getDeathMessage(ServerLevel& level) const;
    int getCombatDuration() const;
    void recheckStatus();
    bool inCombat() const { return inCombat_; }

private:
    // CombatEntry, with the DamageSource reduced to what outlives the hit.
    struct Entry {
        int type;
        float damage;
        std::optional<std::string> fallLocation; // FallLocation id
        float fallDistance;
        int causingId = -1, directId = -1;
        std::optional<Component> causingName, directName;
        std::optional<Component> causingItem; // the attacker's main hand item if it has a custom name
        bool is(std::string_view tag) const;
    };
    const Entry* getMostSignificantFall() const;
    Component getFallMessage(const Entry& knockOff, const Entry& killingBlow) const;
    Component localizedDeathMessage(ServerLevel& level, const Entry& killingBlow) const;

    LivingEntity& mob_;
    std::vector<Entry> entries_;
    int lastDamageTime_ = 0, combatStartTime_ = 0, combatEndTime_ = 0;
    bool inCombat_ = false, takingDamage_ = false;
};

} // namespace mc
