#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "world/phys/vec3.hpp"

namespace mc {

class Entity;
class ServerPlayer;

// A minecraft:damage_type registry entry (DamageType), from the registry data.
struct DamageTypeInfo {
    std::string name;   // registry key
    std::string msgId;  // death.attack.<msgId>
    float exhaustion = 0;
    enum class Scaling { Never, WhenCausedByLivingNonPlayer, Always } scaling = Scaling::Never;
    // DamageEffects: the hurt sound players make.
    enum class Effects { Hurt, Thorns, Drowning, Burning, Poking, Freezing } effects = Effects::Hurt;
    enum class DeathMessageType { Default, FallVariants, IntentionalGameDesign } deathMessageType = DeathMessageType::Default;
};
const DamageTypeInfo& damageType(int id);
int damageTypeId(std::string_view name); // aborts on an unknown type (a porting mistake)

// Port of net.minecraft.world.damagesource.DamageSource: a damage type, the entity that caused it
// (the attacker, a projectile's owner), the one that did it directly (the projectile) and,
// for some (explosions, bad respawn points), where it came from.
//
// The entities are only valid during the hurt call; what outlives it (CombatTracker entries)
// keeps the parts it needs.
class DamageSource {
public:
    explicit DamageSource(int type, Entity* direct = nullptr, Entity* causing = nullptr, std::optional<Vec3> position = std::nullopt)
        : type_(type), direct_(direct), causing_(causing), position_(position) {}
    // new DamageSource(type, causingEntity): direct and causing are the same.
    static DamageSource by(std::string_view type, Entity* entity) { return DamageSource(damageTypeId(type), entity, entity); }
    static DamageSource of(std::string_view type) { return DamageSource(damageTypeId(type)); }

    int typeId() const { return type_; }
    const DamageTypeInfo& type() const { return damageType(type_); }
    std::string_view typeName() const { return type().name; }
    bool is(std::string_view typeName) const { return type().name == typeName; }
    // DamageSource.is(TagKey): a #minecraft:damage_type tag, e.g. "minecraft:is_fire".
    bool isTag(std::string_view tag) const;
    Entity* entity() const { return causing_; }       // getEntity
    Entity* directEntity() const { return direct_; } // getDirectEntity
    bool isDirect() const { return causing_ == direct_; }
    float foodExhaustion() const { return type().exhaustion; }
    bool scalesWithDifficulty() const;
    bool isCreativePlayer() const;
    // getSourcePosition: the explicit position, else the direct entity's.
    std::optional<Vec3> sourcePosition() const;
    const std::optional<Vec3>& sourcePositionRaw() const { return position_; }

private:
    int type_;
    Entity* direct_;
    Entity* causing_;
    std::optional<Vec3> position_;
};

// The level's DamageSources (the ones used so far).
namespace damage_sources {
inline DamageSource inFire() { return DamageSource::of("minecraft:in_fire"); }
inline DamageSource campfire() { return DamageSource::of("minecraft:campfire"); }
inline DamageSource onFire() { return DamageSource::of("minecraft:on_fire"); }
inline DamageSource lava() { return DamageSource::of("minecraft:lava"); }
inline DamageSource hotFloor() { return DamageSource::of("minecraft:hot_floor"); }
inline DamageSource inWall() { return DamageSource::of("minecraft:in_wall"); }
inline DamageSource drown() { return DamageSource::of("minecraft:drown"); }
inline DamageSource starve() { return DamageSource::of("minecraft:starve"); }
inline DamageSource cactus() { return DamageSource::of("minecraft:cactus"); }
inline DamageSource fall() { return DamageSource::of("minecraft:fall"); }
inline DamageSource fellOutOfWorld() { return DamageSource::of("minecraft:out_of_world"); }
inline DamageSource flyIntoWall() { return DamageSource::of("minecraft:fly_into_wall"); }
inline DamageSource generic() { return DamageSource::of("minecraft:generic"); }
inline DamageSource genericKill() { return DamageSource::of("minecraft:generic_kill"); }
inline DamageSource magic() { return DamageSource::of("minecraft:magic"); }
inline DamageSource wither() { return DamageSource::of("minecraft:wither"); }
inline DamageSource sweetBerryBush() { return DamageSource::of("minecraft:sweet_berry_bush"); }
inline DamageSource freeze() { return DamageSource::of("minecraft:freeze"); }
inline DamageSource stalagmite() { return DamageSource::of("minecraft:stalagmite"); }
inline DamageSource fallingBlock(Entity* entity) { return DamageSource::by("minecraft:falling_block", entity); }
inline DamageSource anvil(Entity* entity) { return DamageSource::by("minecraft:falling_anvil", entity); }
DamageSource playerAttack(ServerPlayer& player);
} // namespace damage_sources

} // namespace mc
