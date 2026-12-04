#pragma once

#include <array>
#include <optional>
#include <string_view>

#include "generated/entities.hpp"
#include "nbt/tag.hpp"
#include "network/chat/component.hpp"
#include "util/uuid.hpp"
#include "world/damagesource/damage_source.hpp"
#include "world/entity/synched_entity_data.hpp"
#include "world/level/chunk/level_chunk.hpp"
#include "world/phys/aabb.hpp"
#include "world/phys/vec3.hpp"

namespace mc {

class ServerLevel;
struct SoundRef;
class ServerPlayer;

// net.minecraft.world.entity.EntityDimensions (no attachments: those stay with the EntityType).
struct EntityDimensions {
    float width, height, eyeHeight;
    bool fixed;
};

// net.minecraft.world.entity.MoverType: what moves an entity (Entity.move).
enum class MoverType { Self, Player, Piston, ShulkerBox, Shulker };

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
    // Entity.getBbWidth / getBbHeight / getEyeHeight: the current dimensions (for the pose; the
    // scale attribute isn't applied yet).
    float width() const { return dimensions_.width; }
    float height() const { return dimensions_.height; }
    float eyeHeight() const { return dimensions_.eyeHeight; }
    double eyeY() const { return y + eyeHeight(); }
    // Entity.getDimensions(pose): the type's size, unless the entity has its own per pose.
    virtual EntityDimensions dimensionsFor(int pose) const;
    // Entity.refreshDimensions (vanilla also nudges a grown entity out of blocks: not done yet).
    void refreshDimensions() { dimensions_ = dimensionsFor(pose()); }
    int pose() const { return entityData.getInt(gen::entity_data::Entity::DATA_POSE); } // gen::pose
    void setPose(int pose) {
        entityData.setInt(gen::entity_data::Entity::DATA_POSE, pose);
        refreshDimensions(); // (onSyncedDataUpdated)
    }
    virtual void tick(ServerLevel& level) = 0;
    // Entity.saveWithoutId plus the type's own fields, with "id".
    virtual nbt::Compound save() const = 0;
    // ClientboundAddEntityPacket's data field (block state of a falling block, ...).
    virtual int spawnData() const { return 0; }
    // EntityType.clientTrackingRange, in chunks; EntityType.updateInterval, in ticks.
    int trackingRange() const { return type_->trackingRange; }
    int updateInterval() const { return type_->updateInterval; }

    int id() const { return id_; }
    const UUID& uuid() const { return uuid_; }
    // Entity.getName: the custom name, else the type's description ("entity.minecraft.pig").
    virtual Component name() const;
    // Entity.getDisplayName (no teams yet): the name with the entity tooltip, the UUID as insertion.
    virtual Component displayName() const;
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
    virtual bool isAlive() const { return !removed; }

    // Fire (Entity.remainingFireTicks: below 0 while fire can't take hold yet).
    int remainingFireTicks = -1;
    bool isOnFire() const { return !fireImmune() && remainingFireTicks > 0; }
    // Entity.igniteForTicks: burns for at least that long (and thaws).
    void igniteForTicks(int ticks) {
        if (remainingFireTicks < ticks) remainingFireTicks = ticks;
        entityData.setInt(gen::entity_data::Entity::DATA_TICKS_FROZEN, 0); // clearFreeze
    }
    bool hasVisualFire = false; // "HasVisualFire": shown burning whatever its fire ticks
    virtual bool fireImmune() const { return type_->fireImmune; } // EntityType.fireImmune
    // Entity.hurtServer: true if it took the damage.
    virtual bool hurt(ServerLevel& /*level*/, const DamageSource& /*source*/, float /*amount*/) { return false; }
    bool invulnerable = false; // "Invulnerable" (permanentlyInvulnerable)
    // Entity.isInvulnerableToBase
    bool isInvulnerableToBase(const DamageSource& source) const;
    // Level.broadcastEntityEvent: ClientboundEntityEventPacket to the players that see it, and it.
    void broadcastEntityEvent(ServerLevel& level, int8_t event) const;

    // Falling (Entity.fallDistance) and landing: doCheckFallDamage after a move (players: their
    // move packets), Block.fallOn the block landed on, causeFallDamage.
    double fallDistance = 0;
    void resetFallDistance() { fallDistance = 0; }
    // Entity.teleportTo(x, y, z) / teleportRelative: players are moved by their client (with
    // relative rotation and motion; teleportRelative is relative in everything).
    virtual void teleportTo(ServerLevel& /*level*/, double tx, double ty, double tz) { x = tx, y = ty, z = tz, needsSync = true; }
    virtual void teleportRelative(ServerLevel& level, double dx, double dy, double dz) { teleportTo(level, x + dx, y + dy, z + dz); }
    void doCheckFallDamage(ServerLevel& level, double dx, double dy, double dz, bool onGround);
    virtual bool causeFallDamage(ServerLevel& /*level*/, double /*fallDistance*/, float /*damageModifier*/, const DamageSource& /*source*/) {
        return false;
    }
    bool isSuppressingBounce() const { return isShiftKeyDown(); }
    // EntityFluidInteraction: how deep in water / lava the entity is (as of the last update).
    bool isInWater() const { return wasTouchingWater_; }
    bool isInLava() const { return !firstTick_ && fluidHeight_[1] > 0.0; }
    double fluidHeight(bool lava) const { return fluidHeight_[lava ? 1 : 0]; }
    bool isEyeInFluid(bool lava) const { return eyeInFluid_[lava ? 1 : 0]; }

    // Entity.move(MoverType.PISTON) and applyEffectsFromBlocks over the move: a moving piston
    // shoves the entity.
    void moveByPiston(ServerLevel& level, double dx, double dy, double dz) {
        double fx = x, fy = y, fz = z;
        move(level, MoverType::Piston, {dx, dy, dz});
        applyEffectsFromBlocks(level, fx, fy, fz);
    }

    // Entity.move: collide with blocks (stepping up as high as maxUpStep), land, bounce, step
    // sounds, the block's speed factor. (No entity colliders, no world border, no game events.)
    void move(ServerLevel& level, MoverType type, Vec3 delta);
    // Entity.makeStuckInBlock: the next move is scaled down by this (cobwebs, berry bushes, powder snow).
    virtual void makeStuckInBlock(Vec3 speedMultiplier) {
        resetFallDistance();
        stuckSpeedMultiplier_ = speedMultiplier;
    }
    // Entity.mainSupportingBlockPos: the block it stands on, as checkSupportingBlock found it.
    std::optional<BlockPos> mainSupportingBlockPos;
    // Entity.setOnGroundWithMovement / checkSupportingBlock
    void setOnGroundWithMovement(ServerLevel& level, bool onGround, bool horizontalCollision, std::optional<Vec3> movement);
    // Entity.getOnPos(offset): the block `offset` below the feet, or the supporting block's column.
    BlockPos onPos(ServerLevel& level, float offset) const;
    BlockPos onPosLegacy(ServerLevel& level) const { return onPos(level, 0.2f); }
    // Entity.getBlockPosBelowThatAffectsMyMovement (items and orbs: right under them, 0.999999 down)
    virtual BlockPos blockPosBelowThatAffectsMyMovement(ServerLevel& level) const { return onPos(level, 0.500001f); }
    // Entity.isLocalInstanceAuthoritative: whether this side simulates the entity's falls (not a
    // player's, on the server: its client does).
    virtual bool isLocalInstanceAuthoritative() const { return true; }
    // Entity.maxUpStep: how high a move steps up onto what's in the way.
    virtual float maxUpStep() const { return 0.0f; }
    // Entity.getGravity (getDefaultGravity unless NoGravity), getEffectiveGravity, getAirDrag
    virtual double defaultGravity() const { return 0.0; }
    double gravity() const { return isNoGravity() ? 0.0 : defaultGravity(); }
    virtual double effectiveGravity() const { return gravity(); }
    virtual float airDrag() const { return 0.98f; }
    bool isCrouching() const { return pose() == gen::pose::CROUCHING; }
    virtual bool isSteppingCarefully() const { return isShiftKeyDown(); }

    // SynchedEntityData (Entity.entityData) and the values Entity itself keeps there.
    SynchedEntityData entityData;
    bool getSharedFlag(int flag) const { return (entityData.getByte(gen::entity_data::Entity::DATA_SHARED_FLAGS_ID) & (1 << flag)) != 0; }
    void setSharedFlag(int flag, bool value);
    void setSharedFlagOnFire(bool value) { setSharedFlag(0, value || hasVisualFire); }
    bool isShiftKeyDown() const { return getSharedFlag(1); }
    void setShiftKeyDown(bool value) { setSharedFlag(1, value); }
    bool isSprinting() const { return getSharedFlag(3); }
    virtual void setSprinting(bool value) { setSharedFlag(3, value); }
    bool isSwimming() const { return getSharedFlag(4); }
    void setSwimming(bool value) { setSharedFlag(4, value); }
    bool isInvisible() const { return getSharedFlag(5); }
    void setInvisible(bool value) { setSharedFlag(5, value); }
    bool isFallFlying() const { return getSharedFlag(7); }
    int airSupply() const { return entityData.getInt(gen::entity_data::Entity::DATA_AIR_SUPPLY_ID); }
    void setAirSupply(int air) { entityData.setInt(gen::entity_data::Entity::DATA_AIR_SUPPLY_ID, air); }
    bool isSilent() const { return entityData.getBool(gen::entity_data::Entity::DATA_SILENT); }
    bool isNoGravity() const { return entityData.getBool(gen::entity_data::Entity::DATA_NO_GRAVITY); }
    int ticksFrozen() const { return entityData.getInt(gen::entity_data::Entity::DATA_TICKS_FROZEN); }
    void setTicksFrozen(int ticks) { entityData.setInt(gen::entity_data::Entity::DATA_TICKS_FROZEN, ticks); }
    static constexpr int kTicksRequiredToFreeze = 140; // getTicksRequiredToFreeze
    bool isFullyFrozen() const { return ticksFrozen() >= kTicksRequiredToFreeze; }
    float percentFrozen() const { return static_cast<float>(std::min(ticksFrozen(), kTicksRequiredToFreeze)) / kTicksRequiredToFreeze; }
    // Entity.canFreeze: not a freeze-immune type (LivingEntity: nor wearing leather, nor a spectator)
    virtual bool canFreeze() const;
    bool isInPowderSnow = false, wasInPowderSnow = false;
    // Entity.getKnownMovement: the velocity (players: what their client last moved them by)
    virtual Vec3 knownMovementOf() const { return deltaMovement(); }
    // Entity.getKnownSpeed: how far it moved last tick (players: what their client said)
    virtual Vec3 knownSpeed() const { return lastKnownSpeed_; }
    Vec3 eyePosition() const { return {x, eyeY(), z}; }
    // Entity.calculateViewVector(xRot, yRot); getLookAngle and getHeadLookAngle
    static Vec3 viewVector(float xRot, float yRot);
    Vec3 lookAngle() const { return viewVector(xRot, yRot); }
    Vec3 headLookAngle() const { return viewVector(xRot, yHeadRot()); }
    // "CustomName" as saved (a text component), also sent in DATA_CUSTOM_NAME.
    const std::optional<nbt::Tag>& customName() const { return customName_; }
    void setCustomName(std::optional<nbt::Tag> name);

    // ServerEntity hooks (see server/level/server_entity.hpp).
    virtual bool broadcastToPlayer(const ServerPlayer& /*player*/) const { return true; }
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
    void move(ServerLevel& level, double dx, double dy, double dz) { move(level, MoverType::Self, {dx, dy, dz}); }
    // Entity.maybeBackOffFromEdge (players sneaking stop at edges)
    virtual Vec3 maybeBackOffFromEdge(ServerLevel& /*level*/, Vec3 delta, MoverType /*type*/) { return delta; }
    // Entity.getEntityBounciness, getBlockSpeedFactor
    virtual double entityBounciness() const { return 0.0; }
    virtual float blockSpeedFactor(ServerLevel& level) const;
    // Entity.getMovementEmission: bit 1 sounds, bit 2 game events
    virtual int movementEmission() const { return 3; }
    // Entity.playStepSound and the swim sound (Entity.getSwimSound)
    virtual void playStepSound(ServerLevel& level, BlockPos pos, BlockStateId state);
    void playMuffledStepSound(ServerLevel& level, BlockStateId state);
    void playCombinationStepSounds(ServerLevel& level, BlockStateId primary, BlockStateId secondary);
    BlockPos primaryStepSoundBlockPos(ServerLevel& level, BlockPos affectingPos) const;
    void waterSwimSound(ServerLevel& level);
    virtual std::string_view swimSound() const { return "minecraft:entity.generic.swim"; }
    float moveDist_ = 0.0f, flyDist_ = 0.0f, nextStep_ = 1.0f;
    Vec3 lastKnownSpeed_{0, 0, 0};
    std::optional<Vec3> lastKnownPosition_; // (computeSpeed, each baseTick)
    Vec3 stuckSpeedMultiplier_{};
    bool onGroundNoBlocks_ = false;
    int lastCrystalSoundPlayTick_ = 0;
    float crystalSoundIntensity_ = 0.0f;
    // !Level.noCollision(this, box)
    bool collides(ServerLevel& level, const AABB& box) const;
    // CollisionGetter.findFreePosition: the point in `allowedCenters` closest to `preferred` where a
    // box of the given size doesn't overlap blocks (VoxelShape join ONLY_FIRST + closestPointTo).
    static std::optional<std::array<double, 3>> findFreePosition(ServerLevel& level, const AABB& allowedCenters, double px, double py, double pz,
                                                                 double sizeX, double sizeY, double sizeZ);
    // Entity.moveTowardsClosestSpace
    void moveTowardsClosestSpace(ServerLevel& level, double px, double py, double pz);

    // Entity.baseTick: fluids (with their currents), burning, falling out of the world.
    void baseTick(ServerLevel& level);
    // Entity.checkFallDamage: counts the fall, and the block landed on reacts (Block.fallOn).
    virtual void checkFallDamage(ServerLevel& level, double ya, bool onGround, BlockStateId onState, BlockPos pos);
    // Entity.onBelowWorld: fell out of the world (64 blocks under it).
    virtual void onBelowWorld(ServerLevel& /*level*/) { removed = true; }
    // Entity.updateFluidInteraction: measures the fluids the entity is in and lets their current
    // push it. True if it's in any fluid.
    bool updateFluidInteraction(ServerLevel& level);
    // Entity.applyEffectsFromBlocks after moving from (fx, fy, fz): fire and lava set it alight
    // and hurt it, water puts it out. (Only the blocks at the end of the move are looked at, not
    // the whole path.)
    void applyEffectsFromBlocks(ServerLevel& level, double fx, double fy, double fz);
    virtual bool isPushedByFluid() const { return true; }
    virtual bool shouldPlayLavaHurtSound() const { return true; }
    virtual void doWaterSplashEffect(ServerLevel& level);
public:
    virtual int soundSource() const { return 6; } // Entity.getSoundSource: NEUTRAL
    // Entity.playSound: at the entity, unless it's silent (a player doesn't hear its own).
    void playSound(ServerLevel& level, std::string_view sound, float volume, float pitch);
    void playSound(ServerLevel& level, int32_t sound, float volume, float pitch);
    void playSound(ServerLevel& level, const SoundRef& sound, float volume, float pitch);

protected:
    virtual int soundExclusion() const { return -1; }

    bool firstTick_ = true;
    bool wasTouchingWater_ = false;
    double fluidHeight_[2] = {0, 0}; // water, lava
    bool eyeInFluid_[2] = {false, false};

    // The fields Entity.saveWithoutId writes for every entity, and reading them back (Entity.load).
    void saveBase(nbt::Compound& tag) const;
    void loadBase(const nbt::Compound& tag);

    const gen::EntityTypeInfo* type_;
    EntityDimensions dimensions_;
    std::optional<nbt::Tag> customName_;
    int id_;
    UUID uuid_;
};

namespace entity_nbt {
std::vector<int32_t> uuidInts(const UUID& u);
std::optional<UUID> uuidFrom(const std::vector<int32_t>* v);
} // namespace entity_nbt

} // namespace mc
