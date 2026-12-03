#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "generated/entities.hpp"
#include "nbt/tag.hpp"
#include "util/uuid.hpp"
#include "world/entity/synched_entity_data.hpp"
#include "world/level/chunk/level_chunk.hpp"
#include "world/phys/aabb.hpp"
#include "world/phys/vec3.hpp"

namespace mc {

class ServerLevel;

// The parts of net.minecraft.world.entity.Entity that the simulated non-player entities share:
// position and motion, collision movement, the common saved fields and what ServerEntity needs
// to track them for clients.
class Entity {
public:
    // `typeId`: the minecraft:entity_type id (gen::entity_type::...).
    // Defines Entity's synched data; each subclass constructor defines its own after it, and the
    // concrete class finishes with entityData.build(gen::entity_data::<Class>::kCount).
    Entity(int typeId, int id, UUID uuid, double x, double y, double z);
    virtual ~Entity() = default;

    // The EntityType: size, tracking, default attributes, ...
    const gen::EntityTypeInfo& entityType() const { return *type_; }
    std::string_view type() const { return type_->name; } // minecraft:entity_type key
    // Entity.getBbWidth / getBbHeight (EntityType.getDimensions; nothing scales them yet).
    float width() const { return type_->width; }
    float height() const { return type_->height; }
    virtual void tick(ServerLevel& level) = 0;
    // Entity.saveWithoutId plus the type's own fields, with "id".
    virtual nbt::Compound save() const = 0;
    // ClientboundAddEntityPacket's data field (block state of a falling block, ...).
    virtual int spawnData() const { return 0; }
    virtual float eyeHeight() const { return type_->eyeHeight; } // Entity.getEyeHeight (EntityDimensions.eyeHeight)
    // EntityType.clientTrackingRange, in chunks; EntityType.updateInterval, in ticks.
    int trackingRange() const { return type_->trackingRange; }
    int updateInterval() const { return type_->updateInterval; }

    int id() const { return id_; }
    const UUID& uuid() const { return uuid_; }
    // EntityDimensions.makeBoundingBox (half the width in float, as vanilla).
    AABB boundingBox() const {
        double w = width() / 2.0f, h = height();
        return {x - w, y, z - w, x + w, y + h, z + w};
    }
    ChunkPos chunkPos() const { return ChunkPos::ofBlock(x, z); }

    double x, y, z;
    double vx = 0, vy = 0, vz = 0;
    float yRot = 0, xRot = 0;
    bool onGround = false;
    bool horizontalCollision = false, verticalCollision = false, verticalCollisionBelow = false;
    bool noPhysics = false;
    int tickCount = 0;
    bool removed = false;

    // Fire (Entity.remainingFireTicks: below 0 while fire can't take hold yet).
    int remainingFireTicks = -1;
    bool isOnFire() const { return !fireImmune() && remainingFireTicks > 0; }
    bool hasVisualFire = false; // "HasVisualFire": shown burning whatever its fire ticks
    virtual bool fireImmune() const { return type_->fireImmune; } // EntityType.fireImmune
    // Entity.hurtServer with a damage source of minecraft:damage_type `type` (no attacker).
    virtual bool hurt(ServerLevel& /*level*/, std::string_view /*type*/, float /*amount*/) { return false; }
    // EntityFluidInteraction: how deep in water / lava the entity is (as of the last update).
    bool isInWater() const { return wasTouchingWater_; }
    bool isInLava() const { return !firstTick_ && fluidHeight_[1] > 0.0; }
    double fluidHeight(bool lava) const { return fluidHeight_[lava ? 1 : 0]; }
    bool isEyeInFluid(bool lava) const { return eyeInFluid_[lava ? 1 : 0]; }

    // Entity.move(MoverType.PISTON) and applyEffectsFromBlocks over the move: a moving piston
    // shoves the entity.
    void moveByPiston(ServerLevel& level, double dx, double dy, double dz) {
        double fx = x, fy = y, fz = z;
        move(level, dx, dy, dz);
        applyEffectsFromBlocks(level, fx, fy, fz);
    }

    // SynchedEntityData (Entity.entityData) and the values Entity itself keeps there.
    SynchedEntityData entityData;
    bool getSharedFlag(int flag) const { return (entityData.getByte(gen::entity_data::Entity::DATA_SHARED_FLAGS_ID) & (1 << flag)) != 0; }
    void setSharedFlag(int flag, bool value);
    void setSharedFlagOnFire(bool value) { setSharedFlag(0, value || hasVisualFire); }
    int airSupply() const { return entityData.getInt(gen::entity_data::Entity::DATA_AIR_SUPPLY_ID); }
    void setAirSupply(int air) { entityData.setInt(gen::entity_data::Entity::DATA_AIR_SUPPLY_ID, air); }
    bool isSilent() const { return entityData.getBool(gen::entity_data::Entity::DATA_SILENT); }
    bool isNoGravity() const { return entityData.getBool(gen::entity_data::Entity::DATA_NO_GRAVITY); }
    int ticksFrozen() const { return entityData.getInt(gen::entity_data::Entity::DATA_TICKS_FROZEN); }
    // "CustomName" as saved (a text component), also sent in DATA_CUSTOM_NAME.
    const std::optional<nbt::Tag>& customName() const { return customName_; }
    void setCustomName(std::optional<nbt::Tag> name);

    // ServerEntity hooks (see server/level/server_entity.hpp).
    Vec3 position() const { return {x, y, z}; }
    Vec3 deltaMovement() const { return {vx, vy, vz}; }
    virtual Vec3 trackingPosition() const { return position(); }
    // LivingEntity's SteppedInterpolationHandler: clients replay recorded position steps.
    virtual bool usesSteppedInterpolation() const { return false; }
    virtual float yHeadRot() const { return 0.0f; } // Entity.getYHeadRot
    // Entity.updateDataBeforeSync: last-moment entity data before it's sent.
    virtual void updateDataBeforeSync() {}
    bool needsSync = false;              // send position and velocity at the next update (pushed, teleported, ...)
    bool syncPosition = false;           // a position step to record (bounces), see SteppedInterpolationTracker
    bool syncVelocity = false;           // markHurt: velocity to everyone, the entity included
    bool requiresPrecisePosition = false; // always a full position sync, never deltas

protected:
    // Entity.move(MoverType.SELF): collide with blocks, then the landing block's reaction
    // (Block.updateEntityMovementAfterFallOn) and SlimeBlock.stepOn.
    void move(ServerLevel& level, double dx, double dy, double dz);
    // !Level.noCollision(this, box)
    bool collides(ServerLevel& level, const AABB& box) const;
    // CollisionGetter.findFreePosition: the point in `allowedCenters` closest to `preferred` where a
    // box of the given size doesn't overlap blocks (VoxelShape join ONLY_FIRST + closestPointTo).
    static std::optional<std::array<double, 3>> findFreePosition(ServerLevel& level, const AABB& allowedCenters, double px, double py, double pz,
                                                                 double sizeX, double sizeY, double sizeZ);
    // Entity.moveTowardsClosestSpace
    void moveTowardsClosestSpace(ServerLevel& level, double px, double py, double pz);
    // Entity.getOnPos(offset): the block at the feet, `offset` below them.
    BlockPos onPos(double offset) const;

    // Entity.baseTick: fluids (with their currents), burning, falling out of the world.
    void baseTick(ServerLevel& level);
    // Entity.updateFluidInteraction: measures the fluids the entity is in and lets their current
    // push it. True if it's in any fluid.
    bool updateFluidInteraction(ServerLevel& level);
    // Entity.applyEffectsFromBlocks after moving from (fx, fy, fz): fire and lava set it alight
    // and hurt it, water puts it out. (Only the blocks at the end of the move are looked at, not
    // the whole path.)
    void applyEffectsFromBlocks(ServerLevel& level, double fx, double fy, double fz);
    virtual bool isPushedByFluid() const { return true; }
    virtual int soundSource() const { return 6; }                 // Entity.getSoundSource: NEUTRAL
    virtual bool shouldPlayLavaHurtSound() const { return true; }
    virtual void doWaterSplashEffect(ServerLevel& level);
    void playSound(ServerLevel& level, std::string_view sound, float volume, float pitch);

    bool firstTick_ = true;
    bool wasTouchingWater_ = false;
    double fluidHeight_[2] = {0, 0}; // water, lava
    bool eyeInFluid_[2] = {false, false};

    // The fields Entity.saveWithoutId writes for every entity, and reading them back (Entity.load).
    void saveBase(nbt::Compound& tag) const;
    void loadBase(const nbt::Compound& tag);

    const gen::EntityTypeInfo* type_;
    std::optional<nbt::Tag> customName_;
    int id_;
    UUID uuid_;
};

namespace entity_nbt {
std::vector<int32_t> uuidInts(const UUID& u);
std::optional<UUID> uuidFrom(const std::vector<int32_t>* v);
} // namespace entity_nbt

} // namespace mc
