#include "world/damagesource/damage_source.hpp"

#include <cstdlib>
#include <vector>

#include "core/registries.hpp"
#include "generated/registries.hpp"
#include "server/level/server_player.hpp"
#include "util/json.hpp"
#include "util/log.hpp"

namespace mc {

namespace {
const std::vector<DamageTypeInfo>& damageTypes() {
    static const std::vector<DamageTypeInfo> types = [] {
        std::vector<DamageTypeInfo> out(registries::size("minecraft:damage_type"));
        json::Value all = json::parse(gen::kRegistryElementsJson)["minecraft:damage_type"];
        for (const auto& [name, v] : all.object()) {
            auto id = registries::id("minecraft:damage_type", name);
            if (!id) continue;
            DamageTypeInfo& t = out[*id];
            t.name = name;
            t.msgId = std::string(v["message_id"].string());
            t.exhaustion = static_cast<float>(v["exhaustion"].number());
            std::string_view scaling = v["scaling"].string();
            t.scaling = scaling == "always"                             ? DamageTypeInfo::Scaling::Always
                        : scaling == "when_caused_by_living_non_player" ? DamageTypeInfo::Scaling::WhenCausedByLivingNonPlayer
                                                                        : DamageTypeInfo::Scaling::Never;
            std::string effects = v.has("effects") ? std::string(v["effects"].string()) : "hurt";
            t.effects = effects == "thorns"     ? DamageTypeInfo::Effects::Thorns
                        : effects == "drowning" ? DamageTypeInfo::Effects::Drowning
                        : effects == "burning"  ? DamageTypeInfo::Effects::Burning
                        : effects == "poking"   ? DamageTypeInfo::Effects::Poking
                        : effects == "freezing" ? DamageTypeInfo::Effects::Freezing
                                                : DamageTypeInfo::Effects::Hurt;
            std::string message = v.has("death_message_type") ? std::string(v["death_message_type"].string()) : "default";
            t.deathMessageType = message == "fall_variants"             ? DamageTypeInfo::DeathMessageType::FallVariants
                                 : message == "intentional_game_design" ? DamageTypeInfo::DeathMessageType::IntentionalGameDesign
                                                                        : DamageTypeInfo::DeathMessageType::Default;
        }
        return out;
    }();
    return types;
}
} // namespace

const DamageTypeInfo& damageType(int id) { return damageTypes().at(id); }

int damageTypeId(std::string_view name) {
    auto id = registries::id("minecraft:damage_type", name);
    if (!id) {
        log::error("unknown damage type {}", name);
        std::abort();
    }
    return *id;
}

bool DamageSource::isTag(std::string_view tag) const { return registries::hasTag("minecraft:damage_type", type().name, tag); }

bool DamageSource::scalesWithDifficulty() const {
    switch (type().scaling) {
    case DamageTypeInfo::Scaling::Never: return false;
    case DamageTypeInfo::Scaling::WhenCausedByLivingNonPlayer:
        return dynamic_cast<LivingEntity*>(causing_) && !dynamic_cast<ServerPlayer*>(causing_);
    case DamageTypeInfo::Scaling::Always: return true;
    }
    return false;
}

bool DamageSource::isCreativePlayer() const {
    auto* player = dynamic_cast<ServerPlayer*>(causing_);
    return player && player->gameMode == GameType::Creative; // abilities.instabuild
}

std::optional<Vec3> DamageSource::sourcePosition() const {
    if (position_) return position_;
    if (direct_) return direct_->position();
    return std::nullopt;
}

DamageSource damage_sources::playerAttack(ServerPlayer& player) { return DamageSource::by("minecraft:player_attack", &player); }

} // namespace mc
