#include "world/entity/entity.hpp"

#include <algorithm>

#include <cmath>
#include <functional>
#include <random>

#include "server/level/server_level.hpp"
#include "util/mth.hpp"
#include "server/level/server_player.hpp"
#include "core/registries.hpp"
#include "generated/packet_ids.hpp"
#include "network/connection.hpp"
#include "world/level/block/block_behaviour.hpp"
#include "world/level/material/fluids.hpp"
#include "world/level/block/redstone_blocks.hpp"
#include "world/level/block/entity/hopper.hpp"
#include "world/entity/item_entity.hpp"
#include "world/entity/living_entity.hpp"

namespace mc {

namespace entity_nbt {
std::vector<int32_t> uuidInts(const UUID& u) {
    return {static_cast<int32_t>(u.most >> 32), static_cast<int32_t>(u.most), static_cast<int32_t>(u.least >> 32),
            static_cast<int32_t>(u.least)};
}
std::optional<UUID> uuidFrom(const std::vector<int32_t>* v) {
    if (!v || v->size() != 4) return std::nullopt;
    UUID u;
    u.most = static_cast<uint64_t>(static_cast<uint32_t>((*v)[0])) << 32 | static_cast<uint32_t>((*v)[1]);
    u.least = static_cast<uint64_t>(static_cast<uint32_t>((*v)[2])) << 32 | static_cast<uint32_t>((*v)[3]);
    return u;
}
} // namespace entity_nbt

namespace {
nbt::List doubles(std::initializer_list<double> v) {
    nbt::List l;
    for (double d : v) l.items.push_back(d);
    return l;
}
int floorInt(double v) { return static_cast<int>(std::floor(v)); }
float nextFloat(ServerLevel& level) { return std::uniform_real_distribution<float>(0.0f, 1.0f)(level.random()); }
} // namespace

BlockPos Entity::onPos(ServerLevel& level, float offset) const {
    if (mainSupportingBlockPos) {
        BlockPos on = *mainSupportingBlockPos;
        if (!(offset > 1.0E-5f)) return on;
        BlockStateId below = level.getBlockState(on);
        uint32_t b = blocks::blockOf(below);
        bool keep = (offset <= 0.5 && blocks::hasTag(b, "minecraft:fences")) || blocks::hasTag(b, "minecraft:walls") ||
                    blocks::isInstance(b, "FenceGateBlock");
        return keep ? on : BlockPos{on.x, floorInt(y - offset), on.z};
    }
    return {floorInt(x), floorInt(y - offset), floorInt(z)};
}

bool Entity::collides(ServerLevel& level, const AABB& box) const {
    for (const auto& b : level.collisionBoxes(box))
        if (b.intersects(box)) return true;
    return false;
}

void Entity::setOnGroundWithMovement(ServerLevel& level, bool ground, bool horizontal, std::optional<Vec3> movement) {
    onGround = ground;
    horizontalCollision = horizontal;
    // checkSupportingBlock
    if (ground) {
        AABB box = boundingBox();
        AABB testArea{box.minX, box.minY - 1.0E-6, box.minZ, box.maxX, box.minY, box.maxZ};
        std::optional<BlockPos> supporting = level.findSupportingBlock(position(), testArea);
        if (supporting || onGroundNoBlocks_) {
            mainSupportingBlockPos = supporting;
        } else if (movement) {
            supporting = level.findSupportingBlock(position(), testArea.move(-movement->x, 0.0, -movement->z));
            mainSupportingBlockPos = supporting;
        }
        onGroundNoBlocks_ = !supporting;
    } else {
        onGroundNoBlocks_ = false;
        mainSupportingBlockPos.reset();
    }
}

float Entity::blockSpeedFactor(ServerLevel& level) const {
    BlockStateId state = level.getBlockState(floorInt(x), floorInt(y), floorInt(z));
    uint32_t b = blocks::blockOf(state);
    float here = blocks::behaviour(b).speedFactor;
    if (b == gen::block::WATER || b == gen::block::BUBBLE_COLUMN) return here;
    return here == 1.0f ? blocks::behaviour(blocks::blockOf(level.getBlockState(blockPosBelowThatAffectsMyMovement(level)))).speedFactor : here;
}

namespace {
bool equalFloat(double a, double b) { return std::abs(b - a) < 1.0E-5f; } // Mth.equal
bool isStateClimbable(BlockStateId s) { return blocks::stateHasTag(s, "minecraft:climbable") || blocks::blockOf(s) == gen::block::POWDER_SNOW; }
} // namespace

void Entity::move(ServerLevel& level, MoverType type, Vec3 delta) {
    if (noPhysics) {
        x += delta.x, y += delta.y, z += delta.z;
        horizontalCollision = verticalCollision = verticalCollisionBelow = false;
        return;
    }
    // TODO: limitPistonMovement (a piston moves an entity at most 0.51 a tick along each axis)
    if (stuckSpeedMultiplier_.lengthSqr() > 1.0E-7) {
        if (type != MoverType::Piston) delta = {delta.x * stuckSpeedMultiplier_.x, delta.y * stuckSpeedMultiplier_.y, delta.z * stuckSpeedMultiplier_.z};
        stuckSpeedMultiplier_ = {};
        vx = vy = vz = 0.0;
    }
    delta = maybeBackOffFromEdge(level, delta, type);
    // collide (block colliders only: no shulkers or boats, no world border yet)
    double mx = delta.x, my = delta.y, mz = delta.z;
    collision::collideWithStepUp(boundingBox(), onGround, maxUpStep(), mx, my, mz, [&](const AABB& b) { return level.collisionBoxes(b); });
    Vec3 movement{mx, my, mz};
    double movementLength = movement.lengthSqr();
    if (movementLength > 1.0E-7 || delta.lengthSqr() - movementLength < 1.0E-7) {
        if (fallDistance != 0.0 && movementLength >= 1.0) {
            // A long fall that passes through water or a fall-damage-resetting block doesn't count.
            double length = std::sqrt(movementLength), checkDistance = std::min(length, 8.0);
            Vec3 to{x + mx / length * checkDistance, y + my / length * checkDistance, z + mz / length * checkDistance};
            bool player = dynamic_cast<ServerPlayer*>(this) != nullptr;
            if (level.clip(x, y, z, to.x, to.y, to.z,
                           player ? ServerLevel::ClipBlock::FallDamageResettingPlayer : ServerLevel::ClipBlock::FallDamageResetting,
                           ServerLevel::ClipFluid::Water))
                resetFallDistance();
        }
        x += mx, y += my, z += mz; // (addMovementThisTick: see applyEffectsFromBlocks)
    }
    bool xCollision = !equalFloat(delta.x, mx), zCollision = !equalFloat(delta.z, mz);
    horizontalCollision = xCollision || zCollision;
    bool movedVertically = std::abs(delta.y) > 0.0;
    if (movedVertically || isLocalInstanceAuthoritative()) {
        verticalCollision = delta.y != my;
        verticalCollisionBelow = verticalCollision && delta.y < 0.0;
        setOnGroundWithMovement(level, verticalCollisionBelow, horizontalCollision, movement);
    }
    BlockPos effectPos = onPosLegacy(level);
    BlockStateId effectState = level.getBlockState(effectPos);
    if (isLocalInstanceAuthoritative()) checkFallDamage(level, my, onGround, effectState, effectPos);
    if (removed) return;
    if ((movedVertically && verticalCollision) || horizontalCollision) {
        // restituteMovementAfterCollisions: stop, or bounce off what was hit
        double restitution = isSuppressingBounce() ? 0.0 : entityBounciness();
        Vec3 current = deltaMovement(), after = current;
        if (xCollision) after.x = -current.x * restitution;
        if (zCollision) after.z = -current.z * restitution;
        bool bounced = restitution > 0.0 && (xCollision || zCollision);
        if (verticalCollision) {
            if (verticalCollisionBelow) {
                uint32_t b = blocks::blockOf(effectState);
                double blockBounciness = blocks::behaviour(b).bounceRestitution;
                if (!dynamic_cast<LivingEntity*>(this)) blockBounciness = static_cast<float>(blockBounciness) * 0.8f;
                restitution = !(-current.y <= effectiveGravity()) && !isSuppressingBounce() && !blocks::hasTag(b, "minecraft:suppresses_bounce")
                                  ? std::max(restitution, blockBounciness)
                                  : 0.0;
            }
            double gravityCompensation = 0.0, effectiveDrag = 1.0;
            if (restitution > 0.0) {
                double portionWithMovement = my / current.y;
                gravityCompensation = portionWithMovement * effectiveGravity();
                effectiveDrag = 1.0 + portionWithMovement * (static_cast<double>(airDrag()) - 1.0); // Mth.lerp
                bounced = true;
            }
            after.y = (gravityCompensation - current.y) * effectiveDrag * restitution;
        }
        if (bounced) syncPosition = true; // (Block.bounceOn: nothing in vanilla's blocks yet; GameEvent.BOUNCE)
        vx = after.x, vy = after.y, vz = after.z;
    }
    if (movementEmission() != 0) { // && !isPassenger(): applyMovementEmissionAndPlaySound
        float movedDistance = static_cast<float>(movement.length() * 0.6f);
        float horizontalMovedDistance = static_cast<float>(std::sqrt(mx * mx + mz * mz) * 0.6f);
        BlockPos supportingPos = onPos(level, 1.0E-5f);
        BlockStateId supportingState = level.getBlockState(supportingPos);
        moveDist_ += isStateClimbable(supportingState) ? movedDistance : horizontalMovedDistance;
        flyDist_ += movedDistance;
        if (moveDist_ > nextStep_ && !blocks::isAir(supportingState)) {
            bool onlyEffectState = supportingPos == effectPos;
            // vibrationAndSoundEffectsFromBlock (the game events aren't sent: no sculk yet)
            auto effects = [&](BlockPos pos, BlockStateId state, bool sound) {
                if (blocks::isAir(state)) return false;
                bool steps = (onGround || isStateClimbable(state) || (isCrouching() && my == 0.0)) && !isSwimming(); // (|| isOnRails)
                if (!steps) return false;
                if (sound) { // walkingStepSound
                    playStepSound(level, pos, state);
                    if (blocks::stateHasTag(state, "minecraft:crystal_sound_blocks") && tickCount >= lastCrystalSoundPlayTick_ + 20) {
                        crystalSoundIntensity_ = crystalSoundIntensity_ * static_cast<float>(std::pow(0.997, tickCount - lastCrystalSoundPlayTick_));
                        crystalSoundIntensity_ = std::min(1.0f, crystalSoundIntensity_ + 0.07f);
                        float pitch = 0.5f + crystalSoundIntensity_ * nextFloat(level) * 1.2f;
                        float volume = 0.1f + crystalSoundIntensity_ * 1.2f;
                        playSound(level, "minecraft:block.amethyst_block.chime", volume, pitch);
                        lastCrystalSoundPlayTick_ = tickCount;
                    }
                }
                return true;
            };
            bool sideEffects = effects(effectPos, effectState, (movementEmission() & 1) != 0);
            if (!onlyEffectState) sideEffects |= effects(supportingPos, supportingState, false);
            if (sideEffects) {
                nextStep_ = static_cast<float>(static_cast<int>(moveDist_) + 1); // nextStep
            } else if (isInWater()) {
                nextStep_ = static_cast<float>(static_cast<int>(moveDist_) + 1);
                if (movementEmission() & 1) waterSwimSound(level);
            }
        } // (else: processFlappingMovement, for flying mobs)
    }
    float speedFactor = blockSpeedFactor(level);
    vx *= speedFactor, vz *= speedFactor;
}

void Entity::playStepSound(ServerLevel& level, BlockPos /*pos*/, BlockStateId state) {
    const gen::BlockBehaviourInfo& info = blocks::behaviour(blocks::blockOf(state));
    playSound(level, info.stepSound, info.soundVolume * 0.15f, info.soundPitch);
}

void Entity::playMuffledStepSound(ServerLevel& level, BlockStateId state) {
    const gen::BlockBehaviourInfo& info = blocks::behaviour(blocks::blockOf(state));
    playSound(level, info.stepSound, info.soundVolume * 0.05f, info.soundPitch * 0.8f);
}

void Entity::playCombinationStepSounds(ServerLevel& level, BlockStateId primary, BlockStateId secondary) {
    const gen::BlockBehaviourInfo& info = blocks::behaviour(blocks::blockOf(primary));
    playSound(level, info.stepSound, info.soundVolume * 0.15f, info.soundPitch);
    playMuffledStepSound(level, secondary);
}

BlockPos Entity::primaryStepSoundBlockPos(ServerLevel& level, BlockPos affectingPos) const {
    BlockPos above{affectingPos.x, affectingPos.y + 1, affectingPos.z};
    BlockStateId aboveState = level.getBlockState(above);
    return !blocks::stateHasTag(aboveState, "minecraft:inside_step_sound_blocks") &&
                   !blocks::stateHasTag(aboveState, "minecraft:combination_step_sound_blocks")
               ? affectingPos
               : above;
}

void Entity::waterSwimSound(ServerLevel& level) {
    float speed = std::min(1.0f, static_cast<float>(std::sqrt(vx * vx * 0.2f + vy * vy + vz * vz * 0.2f)) * 0.35f);
    // playSwimSound
    playSound(level, swimSound(), speed, 1.0f + (nextFloat(level) - nextFloat(level)) * 0.4f);
}

void Entity::moveTowardsClosestSpace(ServerLevel& level, double px, double py, double pz) {
    BlockPos pos{floorInt(px), floorInt(py), floorInt(pz)};
    double delta[3] = {px - pos.x, py - pos.y, pz - pos.z};
    Direction closestDirection = Direction::Up;
    double closest = 1.7976931348623157E308;
    for (Direction d : {Direction::North, Direction::South, Direction::West, Direction::East, Direction::Up}) {
        if (blocks::isCollisionFullBlock(level.getBlockState(pos.relative(d)))) continue;
        double v = delta[static_cast<int>(direction::axis(d))];
        bool positive = direction::stepX(d) + direction::stepY(d) + direction::stepZ(d) > 0;
        double oriented = positive ? 1.0 - v : v;
        if (oriented < closest) closest = oriented, closestDirection = d;
    }
    float speed = std::uniform_real_distribution<float>(0.0f, 1.0f)(level.random()) * 0.2f + 0.1f;
    float step = static_cast<float>(direction::stepX(closestDirection) + direction::stepY(closestDirection) + direction::stepZ(closestDirection));
    vx *= 0.75, vy *= 0.75, vz *= 0.75;
    switch (direction::axis(closestDirection)) {
    case Axis::X: vx = step * speed; break;
    case Axis::Y: vy = step * speed; break;
    case Axis::Z: vz = step * speed; break;
    }
}

Entity::Entity(int typeId, int id, UUID uuid, double x, double y, double z)
    : x(x), y(y), z(z), type_(&gen::kEntityTypes[typeId]),
      dimensions_{type_->width, type_->height, type_->eyeHeight, type_->fixed}, id_(id), uuid_(uuid) {
    namespace d = gen::entity_data::Entity;
    using SED = SynchedEntityData;
    entityData.define(d::DATA_SHARED_FLAGS_ID, SED::byteValue(0));
    entityData.define(d::DATA_AIR_SUPPLY_ID, SED::varInt(300)); // getMaxAirSupply
    entityData.define(d::DATA_CUSTOM_NAME_VISIBLE, SED::boolValue(false));
    entityData.define(d::DATA_CUSTOM_NAME, SED::noComponent());
    entityData.define(d::DATA_SILENT, SED::boolValue(false));
    entityData.define(d::DATA_NO_GRAVITY, SED::boolValue(false));
    entityData.define(d::DATA_POSE, SED::varInt(0)); // Pose.STANDING
    entityData.define(d::DATA_TICKS_FROZEN, SED::varInt(0));
}

bool Entity::isInvulnerableToBase(const DamageSource& source) const {
    return removed || (invulnerable && !source.isTag("minecraft:bypasses_invulnerability") && !source.isCreativePlayer()) ||
           (source.isTag("minecraft:is_fire") && fireImmune()) ||
           (source.isTag("minecraft:is_fall") && registries::hasTag("minecraft:entity_type", type(), "minecraft:fall_damage_immune"));
}

void Entity::broadcastEntityEvent(ServerLevel& level, int8_t event) const {
    Packet p(packets::play_cb::ENTITY_EVENT);
    p.writeInt(id());
    p.writeByte(static_cast<uint8_t>(event));
    level.sendToTrackingPlayersAndSelf(*this, p);
}

void Entity::doCheckFallDamage(ServerLevel& level, double dx, double dy, double dz, bool onGround) {
    if (!level.getChunkIfLoaded(chunkPos())) return; // touchingUnloadedChunk
    setOnGroundWithMovement(level, onGround, horizontalCollision, Vec3{dx, dy, dz}); // (checkSupportingBlock)
    BlockPos pos = onPosLegacy(level);
    checkFallDamage(level, dy, onGround, level.getBlockState(pos), pos);
}

namespace {

// Block.pushEntitiesUp for a block whose collision shape grows from `fromHeight` to a full block
// (farmland or a path turning into dirt): what stands in the new part is lifted on top of it.
void pushEntitiesUp(ServerLevel& level, BlockPos pos, double fromHeight) {
    AABB grown{static_cast<double>(pos.x), pos.y + fromHeight, static_cast<double>(pos.z), pos.x + 1.0, pos.y + 1.0, pos.z + 1.0};
    std::vector<Entity*> inside = level.entitiesIn<Entity>(grown); // (level.getEntities: vanilla's section order)
    for (ServerPlayer* p : level.players())
        if (!p->removed && p->boundingBox().intersects(grown)) inside.push_back(p);
    for (Entity* e : inside) {
        // Shapes.collide(Y, box moved up 1, [grown], -1): down onto the new top, at most 1
        double gap = grown.maxY - (e->boundingBox().minY + 1.0);
        double offset = gap > 1.0e-7 ? -1.0 : std::max(-1.0, gap);
        e->teleportRelative(level, 0.0, 1.0 + offset, 0.0);
    }
}

// TurtleEggBlock.destroyEgg: one egg fewer, by chance 1 in `randomness`.
void destroyTurtleEgg(ServerLevel& level, BlockStateId state, BlockPos pos, Entity& entity, int randomness) {
    if (blocks::blockOf(state) != gen::block::TURTLE_EGG) return;
    // canDestroyEgg (no turtles or bats yet; players: no spawn protection yet)
    if (!dynamic_cast<ServerPlayer*>(&entity) && !(dynamic_cast<LivingEntity*>(&entity) && level.gameRules().getBool(GameRules::MobGriefing))) return;
    if (std::uniform_int_distribution<int>(0, randomness - 1)(level.random()) != 0) return;
    static const int32_t kBreak = registries::id("minecraft:sound_event", "minecraft:entity.turtle.egg_break").value_or(-1);
    level.playBlockSound(-1, pos, kBreak, 0.7f, 0.9f + nextFloat(level) * 0.2f);
    int eggs = std::stoi(std::string(blocks::getValue(state, "eggs").value_or("1")));
    if (eggs <= 1) {
        level.destroyBlock(pos, false);
    } else {
        level.setBlock(pos, blocks::setValue(state, "eggs", std::to_string(eggs - 1)), ServerLevel::kUpdateClients);
        level.levelEvent(2001, pos, static_cast<int>(state)); // (GameEvent.BLOCK_DESTROY)
    }
}

// Block.fallOn and its overrides: how the block landed on takes the fall.
void blockFallOn(ServerLevel& level, BlockStateId state, BlockPos pos, Entity& entity, double fallDistance) {
    uint32_t block = blocks::blockOf(state);
    const gen::BlockBehaviourInfo& info = blocks::behaviour(block);
    auto* living = dynamic_cast<LivingEntity*>(&entity);
    if (blocks::isInstance(block, "FarmlandBlock")) {
        if (nextFloat(level) < fallDistance - 0.5 && living) {
            // players: unless under spawn protection (none yet); mobs: the mob_griefing rule
            bool canTrample = dynamic_cast<ServerPlayer*>(&entity) || level.gameRules().getBool(GameRules::MobGriefing);
            if (canTrample && entity.width() * entity.width() * entity.height() > 0.512f) { // turnToBaseBlock
                pushEntitiesUp(level, pos, 15.0 / 16.0);
                level.setBlock(pos, blocks::defaultState(gen::block::DIRT), ServerLevel::kUpdateAll); // (GameEvent.BLOCK_CHANGE)
            }
        }
    } else if (block == gen::block::TURTLE_EGG) {
        destroyTurtleEgg(level, state, pos, entity, 3); // (not by zombies)
    }
    if (blocks::isInstance(block, "HayBlock")) {
        entity.causeFallDamage(level, fallDistance, 0.2f, damage_sources::fall());
    } else if (blocks::isInstance(block, "HoneyBlock")) {
        entity.playSound(level, "minecraft:block.honey_block.slide", 1.0f, 1.0f);
        entity.broadcastEntityEvent(level, 54);
        if (entity.causeFallDamage(level, fallDistance, 0.2f, damage_sources::fall()))
            entity.playSound(level, info.fallSound, info.soundVolume * 0.5f, info.soundPitch * 0.75f);
    } else if (blocks::isInstance(block, "SlimeBlock")) {
        if (!entity.isSuppressingBounce()) entity.causeFallDamage(level, fallDistance, 0.0f, damage_sources::fall());
    } else if (blocks::isInstance(block, "PowderSnowBlock")) {
        if (fallDistance >= 4.0 && living) { // only a sound, for a living entity
            auto sounds = living->fallSounds();
            entity.playSound(level, fallDistance < 7.0 ? sounds.small : sounds.big, 1.0f, 1.0f);
        }
    } else if (blocks::isInstance(block, "PointedDripstoneBlock") && blocks::getValue(state, "vertical_direction") == "up" &&
               blocks::getValue(state, "thickness") == "tip") {
        entity.causeFallDamage(level, fallDistance + 2.5, 2.0f, damage_sources::stalagmite());
    } else {
        entity.causeFallDamage(level, fallDistance * (1.0f - info.fallDistanceReduction), 1.0f, damage_sources::fall());
    }
}
} // namespace

void Entity::checkFallDamage(ServerLevel& level, double ya, bool onGround, BlockStateId onState, BlockPos pos) {
    if (!isInWater() && ya < 0.0) fallDistance -= static_cast<float>(ya);
    if (onGround) {
        if (fallDistance > 0.0) blockFallOn(level, onState, pos, *this, fallDistance); // (+ GameEvent.HIT_GROUND)
        resetFallDistance();
    }
}

Component Entity::name() const {
    if (customName_) return Component::fromNbt(*customName_);
    std::string_view id = type(); // EntityType.getDescription
    size_t colon = id.find(':');
    return Component::translatable("entity." + std::string(id.substr(0, colon)) + "." + std::string(id.substr(colon + 1)));
}

Component Entity::displayName() const {
    Component c = name();
    nbt::Compound hover;
    hover.put("action", std::string("show_entity"));
    hover.put("id", std::string(type()));
    hover.put("uuid", entity_nbt::uuidInts(uuid_));
    hover.put("name", name().toNbt());
    c.hoverEvent = std::move(hover);
    c.insertion = uuid_.toString();
    return c;
}

EntityDimensions Entity::dimensionsFor(int /*pose*/) const { return {type_->width, type_->height, type_->eyeHeight, type_->fixed}; }

void Entity::setSharedFlag(int flag, bool value) {
    auto flags = static_cast<uint8_t>(entityData.getByte(gen::entity_data::Entity::DATA_SHARED_FLAGS_ID));
    flags = value ? flags | (1 << flag) : flags & ~(1 << flag);
    entityData.setByte(gen::entity_data::Entity::DATA_SHARED_FLAGS_ID, static_cast<int8_t>(flags));
}

void Entity::setCustomName(std::optional<nbt::Tag> name) {
    customName_ = std::move(name);
    ByteWriter w; // ComponentSerialization.OPTIONAL_STREAM_CODEC
    w.writeBool(customName_.has_value());
    if (customName_) nbt::writeNetwork(w, *customName_);
    entityData.set(gen::entity_data::Entity::DATA_CUSTOM_NAME, std::move(w.data()));
}

void Entity::saveBase(nbt::Compound& t) const {
    t.put("Pos", doubles({x, y, z}));
    t.put("Motion", doubles({vx, vy, vz}));
    nbt::List rot;
    rot.items.push_back(yRot);
    rot.items.push_back(xRot);
    t.put("Rotation", std::move(rot));
    t.put("fall_distance", fallDistance);
    t.put("Fire", static_cast<int16_t>(remainingFireTicks));
    t.put("Air", static_cast<int16_t>(airSupply()));
    t.put("OnGround", nbt::byteTag(onGround));
    t.put("Invulnerable", nbt::byteTag(invulnerable));
    t.put("PortalCooldown", 0);
    t.put("UUID", entity_nbt::uuidInts(uuid_));
    if (customName_) t.put("CustomName", *customName_);
    if (entityData.getBool(gen::entity_data::Entity::DATA_CUSTOM_NAME_VISIBLE)) t.put("CustomNameVisible", nbt::byteTag(true));
    if (isSilent()) t.put("Silent", nbt::byteTag(true));
    if (isNoGravity()) t.put("NoGravity", nbt::byteTag(true));
    if (hasVisualFire) t.put("HasVisualFire", nbt::byteTag(true));
    if (ticksFrozen() > 0) t.put("TicksFrozen", ticksFrozen());
}

void Entity::loadBase(const nbt::Compound& t) {
    if (const nbt::List* m = t.getList("Motion"); m && m->items.size() == 3)
        vx = m->items[0].asDouble(), vy = m->items[1].asDouble(), vz = m->items[2].asDouble();
    if (const nbt::List* r = t.getList("Rotation"); r && r->items.size() == 2)
        yRot = static_cast<float>(r->items[0].asDouble()), xRot = static_cast<float>(r->items[1].asDouble());
    onGround = t.getBool("OnGround");
    fallDistance = t.getDouble("fall_distance");
    invulnerable = t.getBool("Invulnerable");
    if (t.contains("Fire")) remainingFireTicks = t.getInt("Fire");
    if (t.contains("Air")) setAirSupply(t.getInt("Air"));
    needsSync = true;
    if (const nbt::Tag* name = t.get("CustomName")) setCustomName(*name);
    entityData.setBool(gen::entity_data::Entity::DATA_CUSTOM_NAME_VISIBLE, t.getBool("CustomNameVisible"));
    entityData.setBool(gen::entity_data::Entity::DATA_SILENT, t.getBool("Silent"));
    entityData.setBool(gen::entity_data::Entity::DATA_NO_GRAVITY, t.getBool("NoGravity"));
    entityData.setInt(gen::entity_data::Entity::DATA_TICKS_FROZEN, t.getInt("TicksFrozen"));
    hasVisualFire = t.getBool("HasVisualFire");
}

std::optional<std::array<double, 3>> Entity::findFreePosition(ServerLevel& level, const AABB& allowed, double px, double py, double pz, double sx,
                                                              double sy, double sz) {
    // The block collisions around, grown by half the entity's size: centres inside them collide.
    std::vector<AABB> blocked;
    for (const AABB& b : level.collisionBoxes(allowed.inflate(sx, sy, sz))) blocked.push_back(b.inflate(sx / 2, sy / 2, sz / 2));
    // Discretize like VoxelShape's IndexMerger: every edge inside the allowed box splits it.
    auto axis = [&](double lo, double hi, auto minOf, auto maxOf) {
        std::vector<double> c{lo, hi};
        for (const AABB& b : blocked)
            for (double v : {minOf(b), maxOf(b)})
                if (v > lo && v < hi) c.push_back(v);
        std::sort(c.begin(), c.end());
        c.erase(std::unique(c.begin(), c.end()), c.end());
        return c;
    };
    auto xs = axis(allowed.minX, allowed.maxX, [](const AABB& b) { return b.minX; }, [](const AABB& b) { return b.maxX; });
    auto ys = axis(allowed.minY, allowed.maxY, [](const AABB& b) { return b.minY; }, [](const AABB& b) { return b.maxY; });
    auto zs = axis(allowed.minZ, allowed.maxZ, [](const AABB& b) { return b.minZ; }, [](const AABB& b) { return b.maxZ; });
    std::optional<std::array<double, 3>> best;
    double bestDist = 0;
    for (size_t i = 0; i + 1 < xs.size(); i++)
        for (size_t j = 0; j + 1 < ys.size(); j++)
            for (size_t k = 0; k + 1 < zs.size(); k++) {
                double mx = (xs[i] + xs[i + 1]) / 2, my = (ys[j] + ys[j + 1]) / 2, mz = (zs[k] + zs[k + 1]) / 2;
                bool free = true;
                for (const AABB& b : blocked)
                    if (mx > b.minX && mx < b.maxX && my > b.minY && my < b.maxY && mz > b.minZ && mz < b.maxZ) {
                        free = false;
                        break;
                    }
                if (!free) continue;
                // closestPointTo: the point clamped into the cell; the first nearest one wins
                double cx = std::clamp(px, xs[i], xs[i + 1]), cy = std::clamp(py, ys[j], ys[j + 1]), cz = std::clamp(pz, zs[k], zs[k + 1]);
                double d = (cx - px) * (cx - px) + (cy - py) * (cy - py) + (cz - pz) * (cz - pz);
                if (!best || d < bestDist) best = std::array<double, 3>{cx, cy, cz}, bestDist = d;
            }
    return best;
}

// ---------------------------------------------------------------- fluids and fire

void Entity::playSound(ServerLevel& level, std::string_view sound, float volume, float pitch) {
    playSound(level, registries::id("minecraft:sound_event", sound).value_or(-1), volume, pitch);
}

void Entity::playSound(ServerLevel& level, int32_t sound, float volume, float pitch) {
    if (!isSilent()) level.playSound(soundExclusion(), x, y, z, sound, soundSource(), volume, pitch);
}

void Entity::playSound(ServerLevel& level, const SoundRef& sound, float volume, float pitch) {
    if (!isSilent()) level.playSound(soundExclusion(), x, y, z, sound, soundSource(), volume, pitch);
}

namespace {
float nextFloat(std::mt19937& r) { return std::uniform_real_distribution<float>(0.0f, 1.0f)(r); }
} // namespace

void Entity::doWaterSplashEffect(ServerLevel& level) {
    // (no passengers here)
    float speed = std::min(1.0f, static_cast<float>(std::sqrt(vx * vx * 0.2f + vy * vy + vz * vz * 0.2f)) * 0.2f);
    auto& r = level.random();
    playSound(level, "minecraft:entity.generic.splash", speed, 1.0f + (nextFloat(r) - nextFloat(r)) * 0.4f);
}

bool Entity::updateFluidInteraction(ServerLevel& level) {
    // EntityFluidInteraction.update: the fluids in the (slightly shrunk) bounding box, how high
    // they reach above its bottom, whether the eyes are in them, and the sum of their flows.
    fluidHeight_[0] = fluidHeight_[1] = 0.0;
    eyeInFluid_[0] = eyeInFluid_[1] = false;
    double typeHeight[5] = {0, 0, 0, 0, 0}; // (a tracker per fluid type, as vanilla keeps them)
    struct Current {
        double height = 0, x = 0, y = 0, z = 0;
        int count = 0;
    } current[2];
    AABB box = boundingBox().inflate(-0.001, -0.001, -0.001);
    int x0 = floorInt(box.minX), y0 = floorInt(box.minY), z0 = floorInt(box.minZ);
    int x1 = static_cast<int>(std::ceil(box.maxX)) - 1, y1 = static_cast<int>(std::ceil(box.maxY)) - 1, z1 = static_cast<int>(std::ceil(box.maxZ)) - 1;
    bool loaded = true; // hasFluidAndLoaded (the chunks around must be loaded)
    for (int cx = (x0 - 1) >> 4; cx <= (x1 + 1) >> 4 && loaded; cx++)
        for (int cz = (z0 - 1) >> 4; cz <= (z1 + 1) >> 4 && loaded; cz++) loaded = level.getChunkIfLoaded({cx, cz}) != nullptr;
    bool any = false;
    if (loaded) {
        double eyeY = y + eyeHeight();
        int eyeX = floorInt(x), eyeZ = floorInt(z);
        for (int bx = x0; bx <= x1; bx++)
            for (int by = y0; by <= y1; by++)
                for (int bz = z0; bz <= z1; bz++) {
                    if (by < level.minY() || by > level.maxY()) continue;
                    BlockPos p{bx, by, bz};
                    fluids::FluidState fluid = level.getFluidState(p);
                    if (fluid.isEmpty()) continue;
                    double bottom = by, top = bottom + fluids::height(level, p, fluid);
                    if (top < box.minY) continue;
                    any = true;
                    int family = fluids::isLava(fluid.type) ? 1 : 0;
                    if (bx == eyeX && bz == eyeZ && eyeY >= bottom) {
                        // FluidState.getHeightForCamera: a source under a sturdy bottom face fills the block
                        BlockStateId above = level.getBlockState(p.above());
                        double cameraTop = fluid.isSource() && blocks::isFaceSturdy(above, Direction::Down) ? bottom + 1.0 : top;
                        if (eyeY <= cameraTop) eyeInFluid_[family] = true;
                    }
                    typeHeight[fluid.type] = std::max(top - box.minY, typeHeight[fluid.type]);
                    fluidHeight_[family] = std::max(fluidHeight_[family], typeHeight[fluid.type]);
                    if (isPushedByFluid()) {
                        auto flow = fluids::flow(level, p, fluid);
                        Current& c = current[family];
                        c.height = std::max(typeHeight[fluid.type], c.height);
                        double scale = c.height < 0.4 ? c.height : 1.0;
                        c.x += flow[0] * scale, c.y += flow[1] * scale, c.z += flow[2] * scale;
                        c.count++;
                    }
                }
    }
    // Entity.updateFluidInteraction
    bool inWater = fluidHeight_[0] > 0.0, inLava = fluidHeight_[1] > 0.0;
    if (inWater && !wasTouchingWater_ && !firstTick_) doWaterSplashEffect(level);
    wasTouchingWater_ = inWater;
    auto applyCurrent = [&](const Current& c, double scale) { // CurrentAccumulator.applyTo (not a player)
        if (c.count == 0 || c.x * c.x + c.y * c.y + c.z * c.z < 1.0e-5f) return;
        double len = std::sqrt(c.x * c.x + c.y * c.y + c.z * c.z); // (normalize)
        double ix = c.x / len * scale, iy = c.y / len * scale, iz = c.z / len * scale;
        if (std::abs(vx) < 0.003 && std::abs(vz) < 0.003) {
            double ilen = std::sqrt(ix * ix + iy * iy + iz * iz);
            if (ilen < 0.0045000000000000005 && ilen >= 1.0e-5f) {
                double k = 0.0045000000000000005 / ilen;
                ix *= k, iy *= k, iz *= k;
            } else if (ilen < 0.0045000000000000005) {
                ix = iy = iz = 0;
            }
        }
        vx += ix, vy += iy, vz += iz;
    };
    if (isPushedByFluid()) {
        if (inWater) applyCurrent(current[0], 0.014);
        if (inLava) applyCurrent(current[1], level.fastLava() ? 0.007 : 0.0023333333333333335);
    }
    return any;
}

bool Entity::canFreeze() const { return !registries::hasTag("minecraft:entity_type", type(), "minecraft:freeze_immune_entity_types"); }

Vec3 Entity::viewVector(float xRot, float yRot) {
    constexpr float kDeg = static_cast<float>(3.141592653589793 / 180.0);
    float f = xRot * kDeg, g = -yRot * kDeg;
    float h = mth::cos(g), i = mth::sin(g), j = mth::cos(f), k = mth::sin(f);
    return {static_cast<double>(i * j), static_cast<double>(-k), static_cast<double>(h * j)};
}

void Entity::baseTick(ServerLevel& level) {
    // computeSpeed
    Vec3 position{x, y, z};
    if (!lastKnownPosition_) lastKnownPosition_ = position;
    lastKnownSpeed_ = position - *lastKnownPosition_;
    lastKnownPosition_ = position;
    wasInPowderSnow = isInPowderSnow;
    isInPowderSnow = false;
    updateFluidInteraction(level);
    if (remainingFireTicks > 0) {
        if (fireImmune()) {
            remainingFireTicks = std::min(0, remainingFireTicks); // clearFire
        } else {
            if (remainingFireTicks % 20 == 0 && !isInLava()) hurt(level, damage_sources::onFire(), 1.0f);
            remainingFireTicks--;
        }
    }
    if (y < level.minY() - 64) onBelowWorld(level); // checkBelowWorld
    setSharedFlagOnFire(remainingFireTicks > 0);
    firstTick_ = false;
}

void Entity::applyEffectsFromBlocks(ServerLevel& level, double fx, double fy, double fz) {
    if (removed || noPhysics) return; // isAffectedByBlocks
    bool living = dynamic_cast<LivingEntity*>(this) != nullptr;
    if (onGround) { // Block.stepOn of the block under the feet
        BlockPos onAt = onPosLegacy(level);
        BlockStateId on = level.getBlockState(onAt);
        uint32_t onBlock = blocks::blockOf(on);
        if (onBlock == gen::block::MAGMA_BLOCK && !isSteppingCarefully() && living) { // MagmaBlock
            hurt(level, damage_sources::hotFloor(), 1.0f);
        } else if (onBlock == gen::block::TURTLE_EGG && !isSteppingCarefully()) { // TurtleEggBlock.stepOn
            destroyTurtleEgg(level, on, onAt, *this, 100);
        } else if (onBlock == gen::block::SLIME_BLOCK) { // SlimeBlock.stepOn: sticky
            double absDeltaY = std::abs(vy);
            if (absDeltaY < 0.1 && !isSteppingCarefully()) {
                double scale = 0.4 + absDeltaY * 0.2;
                vx *= scale, vz *= scale;
            }
        } // TODO: RedStoneOreBlock (lights up), sculk sensors and shriekers.
    }
    bool wasOnFire = isOnFire();
    bool wasFreezing = ticksFrozen() > 0;
    int fireTicksBefore = remainingFireTicks;
    // checkInsideBlocks with the StepBasedCollector, as one step: what each block does, then the
    // effects in InsideBlockEffectType order with the hurts registered after them.
    bool freeze = false, clearFreeze = false, fireIgnite = false, lavaIgnite = false, extinguish = false;
    std::vector<float> fireHurts;
    int lavaHurts = 0;
    std::vector<std::function<void()>> beforeExtinguish;
    auto* player = dynamic_cast<ServerPlayer*>(this);
    AABB box = boundingBox().inflate(-1.0e-5, -1.0e-5, -1.0e-5);
    AABB from = box.move(fx - x, fy - y, fz - z);
    AABB swept{std::min(box.minX, from.minX), std::min(box.minY, from.minY), std::min(box.minZ, from.minZ),
               std::max(box.maxX, from.maxX), std::max(box.maxY, from.maxY), std::max(box.maxZ, from.maxZ)};
    for (int bx = floorInt(swept.minX); bx <= floorInt(swept.maxX); bx++)
        for (int by = std::max(level.minY(), floorInt(swept.minY)); by <= std::min(level.maxY(), floorInt(swept.maxY)); by++)
            for (int bz = floorInt(swept.minZ); bz <= floorInt(swept.maxZ); bz++) {
                BlockPos p{bx, by, bz};
                BlockStateId state = level.getBlockState(p);
                if (blocks::isAir(state)) continue;
                uint32_t b = blocks::blockOf(state);
                AABB blockBox{static_cast<double>(bx), static_cast<double>(by), static_cast<double>(bz), bx + 1.0, by + 1.0, bz + 1.0};
                if (blockBox.intersects(swept)) {
                    block_behaviour::redstone_blocks::entityInside(level, p, state, swept); // (pressure plates, tripwire)
                    if (b == gen::block::HOPPER)
                        if (auto* item = dynamic_cast<ItemEntity*>(this)) hopper::entityInside(level, p, state, *item);
                    if (removed) continue;
                    if (b == gen::block::CACTUS) hurt(level, damage_sources::cactus(), 1.0f); // CactusBlock.entityInside
                    if (blocks::isInstance(b, "CampfireBlock") && blocks::getBool(state, "lit") && living)
                        hurt(level, damage_sources::campfire(), b == gen::block::SOUL_CAMPFIRE ? 2.0f : 1.0f);
                    if (b == gen::block::SWEET_BERRY_BUSH && living && type() != "minecraft:fox" && type() != "minecraft:bee") {
                        // SweetBerryBushBlock.entityInside: slows, and hurts what moves in it
                        makeStuckInBlock({0.800000011920929, 0.75, 0.800000011920929});
                        if (blocks::getValue(state, "age") != "0") {
                            Vec3 movement = player ? knownMovementOf() : Vec3{fx - x, fy - y, fz - z}; // (oldPosition - position)
                            double mx = std::abs(movement.x), mz = std::abs(movement.z);
                            if (mx * mx + mz * mz > 0.0 && (mx >= 0.003f || mz >= 0.003f)) hurt(level, damage_sources::sweetBerryBush(), 1.0f);
                        }
                    }
                    if (b == gen::block::COBWEB) { // WebBlock.entityInside
                        auto* l = dynamic_cast<LivingEntity*>(this);
                        bool weaving = l && l->hasEffect(gen::mob_effect::WEAVING);
                        makeStuckInBlock(weaving ? Vec3{0.5, 0.25, 0.5} : Vec3{0.25, 0.05000000074505806, 0.25});
                    }
                    if (b == gen::block::POWDER_SNOW) { // PowderSnowBlock.entityInside
                        BlockStateId in = level.getBlockState(floorInt(x), floorInt(y), floorInt(z)); // getInBlockState
                        if (!living || blocks::blockOf(in) == gen::block::POWDER_SNOW) {
                            makeStuckInBlock({0.8999999761581421, 1.5, 0.8999999761581421});
                            Vec3 known = knownMovementOf();
                            if ((known.x != 0.0 || known.z != 0.0) && std::uniform_int_distribution<int>(0, 1)(level.random()) == 1) {
                                auto between = [&] { return nextFloat(level) * 2.0f - 1.0f; }; // Mth.randomBetween(-1, 1)
                                float sx = between() * 0.083333336f, sz = between() * 0.083333336f;
                                level.sendParticles("minecraft:snowflake", x, by + 1, z, 1, 0.0f, 0.0f, 0.0f, sx, 0.05f, sz, 1); // (ALTERNATIVE)
                            }
                        }
                        beforeExtinguish.push_back([&level, p, this, player] {
                            if (isOnFire() && (level.gameRules().getBool(GameRules::MobGriefing) || player) && level.mayInteract(this, p))
                                level.destroyBlock(p, false);
                        });
                        freeze = true;
                        extinguish = true;
                    }
                }
                if (blocks::isInstance(b, "BaseFireBlock") && blockBox.intersects(swept)) { // BaseFireBlock.entityInside
                    clearFreeze = true;
                    fireIgnite = true;
                    fireHurts.push_back(b == gen::block::SOUL_FIRE ? 2.0f : 1.0f);
                }
                if (b == gen::block::WATER_CAULDRON || b == gen::block::POWDER_SNOW_CAULDRON || b == gen::block::LAVA_CAULDRON) {
                    // getEntityInsideCollisionShape: the cauldron and what's in it
                    double top = b == gen::block::LAVA_CAULDRON ? 16.0 : 6.0 + std::stoi(std::string(blocks::getValue(state, "level").value_or("1"))) * 3.0;
                    bool inside = AABB{bx + 2 / 16.0, by + 4 / 16.0, bz + 2 / 16.0, bx + 14 / 16.0, by + top / 16.0, bz + 14 / 16.0}.intersects(swept);
                    for (const auto& o : gen::kOutlineShapes[gen::kStateOutline[state]])
                        inside |= AABB{bx + o.minX, by + o.minY, bz + o.minZ, bx + o.maxX, by + o.maxY, bz + o.maxZ}.intersects(swept);
                    if (inside && b == gen::block::LAVA_CAULDRON) { // LavaCauldronBlock.entityInside
                        clearFreeze = true;
                        lavaIgnite = true;
                        lavaHurts++;
                    } else if (inside) { // LayeredCauldronBlock.entityInside: putting out a fire empties it a little
                        beforeExtinguish.push_back([&level, p, this, b] {
                            if (!isOnFire() || !level.mayInteract(this, p)) return;
                            BlockStateId now = level.getBlockState(p);
                            if (blocks::blockOf(now) != b) return;
                            int fill = std::stoi(std::string(blocks::getValue(now, "level").value_or("1")));
                            BlockStateId from = b == gen::block::POWDER_SNOW_CAULDRON // (snow melts into water first)
                                                    ? blocks::setValue(blocks::defaultState(gen::block::WATER_CAULDRON), "level", std::to_string(fill))
                                                    : now;
                            level.setBlock(p, fill - 1 == 0 ? blocks::defaultState(gen::block::CAULDRON)
                                                            : blocks::setValue(from, "level", std::to_string(fill - 1))); // (GameEvent.BLOCK_CHANGE)
                        });
                        extinguish = true;
                    }
                }
                fluids::FluidState fluid = fluids::stateOf(state);
                if (fluid.isEmpty()) continue;
                AABB fluidBox{static_cast<double>(bx), static_cast<double>(by), static_cast<double>(bz), bx + 1.0, by + fluids::height(level, p, fluid), bz + 1.0};
                if (!fluidBox.intersects(swept)) continue; // collidedWithFluid
                if (fluids::isLava(fluid.type)) { // LavaFluid.entityInside
                    clearFreeze = true;
                    lavaIgnite = true;
                    lavaHurts++;
                } else {
                    extinguish = true; // WaterFluid.entityInside
                }
            }
    auto& r = level.random();
    if (freeze) { // InsideBlockEffectType.FREEZE
        isInPowderSnow = true;
        if (canFreeze()) setTicksFrozen(std::min(kTicksRequiredToFreeze, ticksFrozen() + 1));
    }
    if (clearFreeze) setTicksFrozen(0); // CLEAR_FREEZE
    if (fireIgnite && !fireImmune()) { // BaseFireBlock.fireIgnite
        if (remainingFireTicks < 0) remainingFireTicks++;
        else if (player) remainingFireTicks += std::uniform_int_distribution<int>(1, 2)(r);
        if (remainingFireTicks >= 0) igniteForTicks(160); // igniteForSeconds(8)
    }
    for (float damage : fireHurts)
        if (!removed) hurt(level, damage_sources::inFire(), damage);
    if (lavaIgnite && !removed && !fireImmune() && remainingFireTicks < 300) remainingFireTicks = 300; // lavaIgnite: igniteForSeconds(15)
    for (int i = 0; i < lavaHurts && !removed; i++) { // Entity.lavaHurt
        if (fireImmune()) break;
        if (hurt(level, damage_sources::lava(), 4.0f) && shouldPlayLavaHurtSound()) playSound(level, "minecraft:entity.generic.burn", 0.4f, 2.0f + nextFloat(r) * 0.4f);
    }
    for (auto& before : beforeExtinguish)
        if (!removed) before();
    if (extinguish && !removed) remainingFireTicks = std::min(0, remainingFireTicks); // clearFire
    // (isInRain: clearFire, with weather)
    if ((wasOnFire && !isOnFire()) || (wasFreezing && ticksFrozen() <= 0)) // playEntityOnFireExtinguishedSound
        playSound(level, "minecraft:entity.generic.extinguish_fire", 0.7f, 1.6f + (nextFloat(r) - nextFloat(r)) * 0.4f);
    bool ignitedThisTick = remainingFireTicks > fireTicksBefore;
    if (!isOnFire() && !ignitedThisTick) remainingFireTicks = -1; // -getFireImmuneTicks()
}

} // namespace mc
