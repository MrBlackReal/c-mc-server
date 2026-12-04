// LivingEntity's movement: aiStep's travel through air and fluids (net.minecraft.world.entity.LivingEntity).
#include "world/entity/living_entity.hpp"

#include <algorithm>
#include <cmath>

#include "server/level/server_level.hpp"
#include "server/level/server_player.hpp"
#include "util/mth.hpp"
#include "world/item/item_logic.hpp"
#include "world/level/block/block_behaviour.hpp"
#include "world/level/material/fluids.hpp"

namespace mc {

namespace {
constexpr float kDegToRad = static_cast<float>(3.141592653589793 / 180.0);

// LivingEntity.computeModifiedFriction
float modifiedFriction(float friction, float modifier) { return std::clamp(1.0f - (1.0f - friction) * modifier, 0.0f, 1.0f); }
} // namespace

double LivingEntity::effectiveGravity() const {
    bool isFalling = vy <= 0.0;
    return isFalling && hasEffect(gen::mob_effect::SLOW_FALLING) ? std::min(gravity(), 0.01) : gravity();
}

float LivingEntity::airDrag() const {
    // (omnidirectionalAirMover: 0.91 for flying mobs)
    return modifiedFriction(0.98f, static_cast<float>(attributeValue(gen::attribute::AIR_DRAG_MODIFIER)));
}

float LivingEntity::blockSpeedFactor(ServerLevel& level) const {
    float efficiency = static_cast<float>(attributeValue(gen::attribute::MOVEMENT_EFFICIENCY));
    float base = Entity::blockSpeedFactor(level);
    return base + efficiency * (1.0f - base); // Mth.lerp
}

void LivingEntity::moveRelative(float moveSpeed, Vec3 input) {
    double length = input.lengthSqr();
    if (length < 1.0E-7) return; // getInputVector: Vec3.ZERO
    Vec3 movement = (length > 1.0 ? input.scale(1.0 / std::sqrt(length)) : input).scale(moveSpeed);
    float sin = mth::sin(yRot * kDegToRad), cos = mth::cos(yRot * kDegToRad);
    vx += movement.x * cos - movement.z * sin;
    vy += movement.y;
    vz += movement.z * cos + movement.x * sin;
}

bool LivingEntity::isFree(ServerLevel& level, double dx, double dy, double dz) {
    AABB box = boundingBox().move(dx, dy, dz);
    if (collides(level, box)) return false;
    // !Level.containsAnyLiquid
    for (int bx = static_cast<int>(std::floor(box.minX)); bx < static_cast<int>(std::ceil(box.maxX)); bx++)
        for (int by = static_cast<int>(std::floor(box.minY)); by < static_cast<int>(std::ceil(box.maxY)); by++)
            for (int bz = static_cast<int>(std::floor(box.minZ)); bz < static_cast<int>(std::ceil(box.maxZ)); bz++)
                if (!fluids::stateOf(level.getBlockState(bx, by, bz)).isEmpty()) return false;
    return true;
}

void LivingEntity::aiStep(ServerLevel& level) {
    // (noJumpDelay, head lerping, equipment ticks: with mobs)
    if (dynamic_cast<ServerPlayer*>(this)) { // is(EntityTypes.PLAYER)
        if (vx * vx + vz * vz < 9.0E-6) vx = vz = 0.0;
    } else {
        if (std::abs(vx) < 0.003) vx = 0.0;
        if (std::abs(vz) < 0.003) vz = 0.0;
    }
    if (std::abs(vy) < 0.003) vy = 0.0;
    // TODO (5): applyInput, serverAiStep and jumping, with mobs
    // (isFallFlying: updateFallFlying, with gliding)
    if (hasEffect(gen::mob_effect::SLOW_FALLING) || hasEffect(gen::mob_effect::LEVITATION)) resetFallDistance();
    Vec3 before = position();
    travel(level, {xxa, yya, zza}); // (canSimulateMovement && isEffectiveAi: always, on the server)
    // applyEffectsFromBlocks over this tick's moves: the accepted ones from outside, then travel's
    Vec3 from = movementStart_.value_or(before);
    movementStart_.reset();
    applyEffectsFromBlocks(level, from.x, from.y, from.z);
    // freezing
    if (!isInPowderSnow || !canFreeze()) setTicksFrozen(std::max(0, ticksFrozen() - 2));
    removeFrost();
    tryAddFrost(level);
    if (tickCount % 40 == 0 && isFullyFrozen() && canFreeze()) hurt(level, damage_sources::freeze(), 1.0f);
    // TODO (5): pushEntities; isSensitiveToWater (endermen, ...)
}

bool LivingEntity::canFreeze() const {
    if (const auto* player = dynamic_cast<const ServerPlayer*>(this); player && player->isSpectator()) return false;
    for (EquipmentSlot slot : {EquipmentSlot::Feet, EquipmentSlot::Legs, EquipmentSlot::Chest, EquipmentSlot::Head})
        if (items::hasTag(const_cast<LivingEntity*>(this)->itemBySlot(slot).item, "minecraft:freeze_immune_wearables")) return false;
    return Entity::canFreeze();
}

void LivingEntity::tryAddFrost(ServerLevel& level) {
    if (blocks::isAir(level.getBlockState(onPosLegacy(level))) || ticksFrozen() <= 0) return;
    if (AttributeInstance* moveSpeed = attribute(gen::attribute::MOVEMENT_SPEED))
        moveSpeed->addTransientModifier({"minecraft:powder_snow", -0.05f * percentFrozen(), 0});
}

void LivingEntity::travel(ServerLevel& level, Vec3 input) {
    bool inLiquid = isInWater() || isInLava();
    if (inLiquid && isAffectedByFluids()) travelInFluid(level, input); // shouldTravelInFluid (canStandOnFluid: striders)
    else if (isFallFlying()) travelFallFlying(level, input);
    else travelInAir(level, input);
}

void LivingEntity::travelInAir(ServerLevel& level, Vec3 input) {
    BlockPos posBelow = blockPosBelowThatAffectsMyMovement(level);
    float blockFriction = onGround ? modifiedFriction(blocks::behaviour(blocks::blockOf(level.getBlockState(posBelow))).friction,
                                                      static_cast<float>(attributeValue(gen::attribute::FRICTION_MODIFIER)))
                                   : 1.0f;
    // handleRelativeFrictionAndCalculateMovement
    float frictionSpeed = onGround ? (blockFriction > 0.6 ? speed * (0.21600002f / (blockFriction * blockFriction * blockFriction)) : speed)
                                   : flyingSpeed();
    moveRelative(frictionSpeed, input);
    bool climbing = onClimbable(level);
    if (climbing) { // handleOnClimbable
        resetFallDistance();
        vx = std::clamp(vx, -0.15000000596046448, 0.15000000596046448);
        vz = std::clamp(vz, -0.15000000596046448, 0.15000000596046448);
        vy = std::max(vy, -0.15000000596046448);
        BlockStateId in = level.getBlockState(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)));
        if (vy < 0.0 && blocks::blockOf(in) != gen::block::SCAFFOLDING && isShiftKeyDown() && dynamic_cast<ServerPlayer*>(this)) vy = 0.0;
    }
    move(level, MoverType::Self, deltaMovement());
    Vec3 movement = deltaMovement();
    // (|| wasInPowderSnow && canEntityWalkOnPowderSnow: with freezing)
    if ((horizontalCollision || jumping) && onClimbable(level)) movement.y = 0.2;

    double movementY = movement.y;
    if (const MobEffectInstance* levitation = effect(gen::mob_effect::LEVITATION)) {
        movementY += (0.05 * (levitation->amplifier + 1) - movement.y) * 0.2;
    } else {
        movementY -= effectiveGravity(); // (on the server, chunks are always there)
    }
    // (shouldDiscardFriction: no friction for some mobs)
    float airDragModifier = static_cast<float>(attributeValue(gen::attribute::AIR_DRAG_MODIFIER));
    float airDragValue = modifiedFriction(0.91f, airDragModifier);
    float friction = blockFriction * airDragValue;
    float verticalFriction = modifiedFriction(0.98f, airDragModifier); // (omnidirectionalAirMover: airDrag)
    vx = movement.x * friction;
    vy = movementY * verticalFriction;
    vz = movement.z * friction;
}

namespace {
// LivingEntity.getFluidFallingAdjustedMovement
Vec3 fluidFallingAdjusted(double baseGravity, bool isFalling, Vec3 movement, bool sprinting) {
    if (baseGravity == 0.0 || sprinting) return movement;
    double yd;
    if (isFalling && std::abs(movement.y - 0.005) >= 0.003 && std::abs(movement.y - baseGravity / 16.0) < 0.003) yd = -0.003;
    else yd = movement.y - baseGravity / 16.0;
    return {movement.x, yd, movement.z};
}
} // namespace

void LivingEntity::travelInFluid(ServerLevel& level, Vec3 input) {
    bool isFalling = vy <= 0.0;
    double oldY = y;
    double baseGravity = effectiveGravity();
    if (isInWater()) { // travelInWater
        float slowDown = isSprinting() ? 0.9f : waterSlowDown();
        float moveSpeed = 0.02f;
        float waterWalker = static_cast<float>(attributeValue(gen::attribute::WATER_MOVEMENT_EFFICIENCY));
        if (!onGround) waterWalker *= 0.5f;
        if (waterWalker > 0.0f) {
            slowDown += (0.54600006f - slowDown) * waterWalker;
            moveSpeed += (speed - moveSpeed) * waterWalker;
        }
        if (hasEffect(gen::mob_effect::DOLPHINS_GRACE)) slowDown = 0.96f;
        moveRelative(moveSpeed, input);
        move(level, MoverType::Self, deltaMovement());
        Vec3 movement = deltaMovement();
        if (horizontalCollision && onClimbable(level)) movement.y = 0.2;
        movement = {movement.x * slowDown, movement.y * 0.8f, movement.z * slowDown};
        movement = fluidFallingAdjusted(baseGravity, isFalling, movement, isSprinting());
        vx = movement.x, vy = movement.y, vz = movement.z;
    } else { // travelInLava
        moveRelative(0.02f, input);
        move(level, MoverType::Self, deltaMovement());
        if (fluidHeight(true) <= fluidJumpThreshold()) { // isInShallowFluid
            Vec3 movement{vx * 0.5, vy * 0.8f, vz * 0.5};
            movement = fluidFallingAdjusted(baseGravity, isFalling, movement, isSprinting());
            vx = movement.x, vy = movement.y, vz = movement.z;
        } else {
            vx *= 0.5, vy *= 0.5, vz *= 0.5;
        }
        if (baseGravity != 0.0) vy += -baseGravity / 4.0;
    }
    // jumpOutOfFluid
    if (horizontalCollision && isFree(level, vx, vy + 0.6f - y + oldY, vz)) vy = 0.3f;
    // (floatInLiquidWhileRidden: with riding)
}

void LivingEntity::travelFallFlying(ServerLevel& level, Vec3 input) {
    if (onClimbable(level)) {
        travelInAir(level, input);
        setSharedFlag(7, true); // stopFallFlying
        setSharedFlag(7, false);
        return;
    }
    double lastSpeed = std::sqrt(vx * vx + vz * vz);
    // updateFallFlyingMovement
    float realXRot = xRot * kDegToRad, realYRot = -yRot * kDegToRad; // calculateViewVector(xRot, yRot)
    float yCos = mth::cos(realYRot), ySin = mth::sin(realYRot), xCos = mth::cos(realXRot), xSin = mth::sin(realXRot);
    Vec3 look{static_cast<double>(ySin * xCos), static_cast<double>(-xSin), static_cast<double>(yCos * xCos)};
    float leanAngle = xRot * kDegToRad;
    double lookHorLength = std::sqrt(look.x * look.x + look.z * look.z);
    double moveHorLength = std::sqrt(vx * vx + vz * vz);
    double g = effectiveGravity();
    double cosLean = std::cos(leanAngle);
    double liftForce = cosLean * cosLean;
    Vec3 m{vx, vy + g * (-1.0 + liftForce * 0.75), vz};
    if (m.y < 0.0 && lookHorLength > 0.0) {
        double convert = m.y * -0.1 * liftForce;
        m = {m.x + look.x * convert / lookHorLength, m.y + convert, m.z + look.z * convert / lookHorLength};
    }
    if (leanAngle < 0.0f && lookHorLength > 0.0) {
        double convert = moveHorLength * -mth::sin(leanAngle) * 0.04;
        m = {m.x - look.x * convert / lookHorLength, m.y + convert * 3.2, m.z - look.z * convert / lookHorLength};
    }
    if (lookHorLength > 0.0) {
        m.x += (look.x / lookHorLength * moveHorLength - m.x) * 0.1;
        m.z += (look.z / lookHorLength * moveHorLength - m.z) * 0.1;
    }
    vx = m.x * 0.99f, vy = m.y * 0.98f, vz = m.z * 0.99f;
    move(level, MoverType::Self, deltaMovement());
    // handleFallFlyingCollisions: flying into a wall
    if (horizontalCollision) {
        double newSpeed = std::sqrt(vx * vx + vz * vz);
        float dmg = static_cast<float>((lastSpeed - newSpeed) * 10.0 - 3.0);
        if (dmg > 0.0f) {
            auto sounds = fallSounds(); // getFallDamageSound
            playSound(level, static_cast<int>(dmg) > 4 ? sounds.big : sounds.small, 1.0f, 1.0f);
            hurt(level, damage_sources::flyIntoWall(), dmg);
        }
    }
}

} // namespace mc
