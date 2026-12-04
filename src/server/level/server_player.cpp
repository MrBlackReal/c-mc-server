#include "server/level/server_player.hpp"

#include <algorithm>
#include <climits>
#include <cmath>

#include "core/component/codec.hpp"
#include "core/registries.hpp"
#include "generated/behaviour.hpp"
#include "generated/packet_ids.hpp"
#include "network/connection.hpp"
#include "server/network/listeners.hpp"
#include "world/entity/dismount_helper.hpp"
#include "world/entity/experience_orb.hpp"
#include "world/level/block/block_state.hpp"
#include "world/item/enchantment/enchantment_helper.hpp"
#include "world/item/item_logic.hpp"
#include "util/mth.hpp"
#include "world/level/material/fluids.hpp"

namespace mc {

Component ServerPlayer::displayName() const {
    Component name = Component::literal(profile().name);
    nbt::Compound click;
    click.put("action", std::string("suggest_command"));
    click.put("command", "/tell " + profile().name + " ");
    nbt::Compound hover;
    hover.put("action", std::string("show_entity"));
    hover.put("id", std::string("minecraft:player"));
    const UUID& u = profile().id;
    hover.put("uuid", std::vector<int32_t>{static_cast<int32_t>(u.most >> 32), static_cast<int32_t>(u.most), static_cast<int32_t>(u.least >> 32),
                                           static_cast<int32_t>(u.least)});
    hover.put("name", Component::literal(profile().name).toNbt());
    name.clickEvent = std::move(click);
    name.hoverEvent = std::move(hover);
    name.insertion = profile().name;
    return name;
}

void writeProfileProperties(ByteWriter& out, const GameProfile& profile) {
    out.writeVarInt(static_cast<int32_t>(profile.properties.size()));
    for (const auto& p : profile.properties) {
        out.writeUtf(p.name);
        out.writeUtf(p.value);
        out.writeBool(p.signature.has_value());
        if (p.signature) out.writeUtf(*p.signature);
    }
}

GameType gameTypeByName(std::string_view name, GameType fallback) {
    if (name == "survival" || name == "0") return GameType::Survival;
    if (name == "creative" || name == "1") return GameType::Creative;
    if (name == "adventure" || name == "2") return GameType::Adventure;
    if (name == "spectator" || name == "3") return GameType::Spectator;
    return fallback;
}

// ---------------------------------------------------------------- PlayerChunkSender

void PlayerChunkSender::sendNextChunks(ServerPlayer& player) {
    if (unacknowledgedBatches_ >= maxUnacknowledgedBatches_) return;
    float maxBatchSize = std::max(1.0f, desiredChunksPerTick_);
    batchQuota_ = std::min(batchQuota_ + desiredChunksPerTick_, maxBatchSize);
    if (batchQuota_ < 1.0f || pending_.empty()) return;

    ChunkPos center = player.chunkPosition();
    std::vector<ChunkPos> chunks;
    chunks.reserve(pending_.size());
    for (int64_t packed : pending_)
        chunks.push_back({static_cast<int32_t>(packed & 0xffffffff), static_cast<int32_t>(packed >> 32)});
    size_t count = std::min(chunks.size(), static_cast<size_t>(std::floor(batchQuota_)));
    std::partial_sort(chunks.begin(), chunks.begin() + static_cast<std::ptrdiff_t>(count), chunks.end(),
                      [&](ChunkPos a, ChunkPos b) { return center.distanceSquared(a) < center.distanceSquared(b); });
    chunks.resize(count);

    Connection& conn = player.connection();
    unacknowledgedBatches_++;
    conn.send(Packet(packets::play_cb::CHUNK_BATCH_START));
    ServerLevel& level = player.level();
    for (ChunkPos pos : chunks) {
        // Chunks are sent once lit; lighting one can change its neighbours' light, which players
        // who don't have this chunk yet hear about first (it's still on their border).
        LevelChunk& chunk = level.getLitChunk(pos);
        if (level.onLightWork) level.onLightWork();
        pending_.erase(pos.pack());
        Packet p(packets::play_cb::LEVEL_CHUNK_WITH_LIGHT);
        chunk.writeChunkWithLight(p, [&](ByteWriter& out) { level.writeLightData(out, pos); });
        conn.send(p);
    }
    Packet done(packets::play_cb::CHUNK_BATCH_FINISHED);
    done.writeVarInt(static_cast<int32_t>(chunks.size()));
    conn.send(done);
    batchQuota_ -= static_cast<float>(chunks.size());
}

void PlayerChunkSender::onBatchReceived(float desiredChunksPerTick) {
    unacknowledgedBatches_ = std::max(0, unacknowledgedBatches_ - 1);
    desiredChunksPerTick_ = std::isnan(desiredChunksPerTick) ? 0.01f : std::clamp(desiredChunksPerTick, 0.01f, 64.0f);
    if (unacknowledgedBatches_ == 0) batchQuota_ = 1.0f;
    maxUnacknowledgedBatches_ = 10;
}

// ---------------------------------------------------------------- ServerPlayer

ServerPlayer::ServerPlayer(int entityId, GameProfile profile, ServerLevel& level, Connection& connection, ClientInformation info)
    : LivingEntity(gen::entity_type::PLAYER, entityId, profile.id, 0.0, 0.0, 0.0), profile_(std::move(profile)), level_(&level),
      connection_(&connection) {
    namespace avatar = gen::entity_data::Avatar;
    namespace player = gen::entity_data::Player;
    using SED = SynchedEntityData;
    entityData.define(avatar::DATA_PLAYER_MAIN_HAND, SED::varInt(1)); // HumanoidArm.RIGHT
    entityData.define(avatar::DATA_PLAYER_MODE_CUSTOMISATION, SED::byteValue(0));
    entityData.define(player::DATA_PLAYER_ABSORPTION_ID, SED::floatValue(0.0f));
    entityData.define(player::DATA_SCORE_ID, SED::varInt(0));
    entityData.define(player::DATA_SHOULDER_PARROT_LEFT, SED::varInt(0)); // OptionalInt.empty()
    entityData.define(player::DATA_SHOULDER_PARROT_RIGHT, SED::varInt(0));
    entityData.build(player::kCount, "minecraft:player");
    refreshDimensions();
    inventoryMenu = std::make_unique<InventoryMenu>(*this, inventory);
    containerMenu = inventoryMenu.get();
    updateOptions(info);
    cooldowns.onChanged = [this](const std::string& group, int duration) {
        Packet p(packets::play_cb::COOLDOWN);
        p.writeUtf(group);
        p.writeVarInt(duration);
        connection_->send(p);
    };
}

bool ServerPlayer::isEquipped(int32_t item) {
    // Player.isEquipped: worn in the slot its equippable component names
    for (EquipmentSlot slot : kEquipmentSlots) {
        ItemStack& stack = itemBySlot(slot);
        if (stack.isEmpty() || stack.item != item) continue;
        auto equippable = items::effectiveComponent(stack, "minecraft:equippable");
        const nbt::Compound* e = equippable ? equippable->asCompound() : nullptr;
        if (e && e->getString("slot") == equipmentSlotName(slot)) return true;
    }
    return false;
}

void ServerPlayer::teleportTo(ServerLevel& level, double tx, double ty, double tz) {
    if (!game) return LivingEntity::teleportTo(level, tx, ty, tz);
    // Relative.union(DELTA, ROTATION): Y_ROT 8 | X_ROT 16 | DELTA_X 32 | DELTA_Y 64 | DELTA_Z 128 | ROTATE_DELTA 256
    game->teleport(tx, ty, tz, 0.0f, 0.0f, 8 | 16 | 32 | 64 | 128 | 256);
}

void ServerPlayer::teleportRelative(ServerLevel& level, double dx, double dy, double dz) {
    if (!game) return LivingEntity::teleportRelative(level, dx, dy, dz);
    game->teleport(dx, dy, dz, 0.0f, 0.0f, 511); // Relative.ALL
}

void ServerPlayer::updateOptions(const ClientInformation& info) {
    clientInfo = info;
    entityData.setByte(gen::entity_data::Avatar::DATA_PLAYER_MODE_CUSTOMISATION, static_cast<int8_t>(info.modelCustomisation));
    entityData.setInt(gen::entity_data::Avatar::DATA_PLAYER_MAIN_HAND, info.mainHand);
}

EntityDimensions ServerPlayer::dimensionsFor(int pose) const {
    // Avatar.getDefaultDimensions: POSES, or standing (LivingEntity.getDimensions has the same
    // sleeping size).
    const gen::PoseDimensions* standing = nullptr;
    for (const auto& d : gen::kAvatarPoses) {
        if (d.pose == pose) return {d.width, d.height, d.eyeHeight, d.fixed};
        if (d.pose == gen::pose::STANDING) standing = &d;
    }
    return {standing->width, standing->height, standing->eyeHeight, standing->fixed};
}

void ServerPlayer::setSprinting(bool value) {
    LivingEntity::setSprinting(value);
    AttributeInstance* speed = attribute(gen::attribute::MOVEMENT_SPEED);
    speed->removeModifier("minecraft:sprinting");
    if (value) speed->addTransientModifier({"minecraft:sprinting", static_cast<double>(0.3f), 2}); // SPEED_MODIFIER_SPRINTING
}

void ServerPlayer::saveEntityData(nbt::Compound& tag) const {
    saveBase(tag);
    saveLiving(tag);
    tag.put("spawn_extra_particles_on_fall", nbt::byteTag(spawnExtraParticlesOnFall));
}

void ServerPlayer::loadEntityData(const nbt::Compound& tag) {
    loadBase(tag);
    loadLiving(tag);
    spawnExtraParticlesOnFall = tag.getBool("spawn_extra_particles_on_fall");
    if (isSleeping()) clearSleepingPos(), setPose(gen::pose::STANDING); // ServerPlayer.readAdditionalSaveData: stopSleeping
    setYHeadRot(yRot);
}

// ---------------------------------------------------------------- ticking

void ServerPlayer::tick(ServerLevel& /*level*/) {
    // ServerPlayer.tick (connection.tickClientLoadTimeout and gameMode.tick are the listener's).
    if (damageCooldownTime > 0) damageCooldownTime--; // (LivingEntity.baseTick skips players)
    containerMenu->broadcastChanges();
    if (!containerMenu->stillValid(*this)) closeContainer();
    // TODO: spectator cameras, advancement triggers, falling and lava-on-vehicle tracking.
    updatePlayerAttributes();
}

void ServerPlayer::updatePlayerAttributes() {
    bool creative = gameMode == GameType::Creative;
    if (AttributeInstance* range = attribute(gen::attribute::BLOCK_INTERACTION_RANGE)) {
        if (creative) range->addOrUpdateTransientModifier({"minecraft:creative_mode_block_range", 0.5, 0});
        else range->removeModifier("minecraft:creative_mode_block_range");
    }
    if (AttributeInstance* range = attribute(gen::attribute::ENTITY_INTERACTION_RANGE)) {
        if (creative) range->addOrUpdateTransientModifier({"minecraft:creative_mode_entity_range", 2.0, 0});
        else range->removeModifier("minecraft:creative_mode_entity_range");
    }
    if (AttributeInstance* range = attribute(gen::attribute::WAYPOINT_TRANSMIT_RANGE)) {
        if (isShiftKeyDown()) range->addOrUpdateTransientModifier({"minecraft:waypoint_transmit_range_crouch", -1.0, 2}); // (isCrouching)
        else range->removeModifier("minecraft:waypoint_transmit_range_crouch");
    }
}

void ServerPlayer::doTick() {
    ServerLevel& lvl = level();
    // Player.tick
    noPhysics = isSpectator();
    if (isSpectator()) onGround = false;
    if (takeXpDelay > 0) takeXpDelay--;
    // (sleepCounter and waking at daybreak: ServerGamePacketListener::tickSleeping)
    livingTick(lvl); // super.tick(): LivingEntity.tick
    x = std::clamp(x, -2.9999999E7, 2.9999999E7);
    z = std::clamp(z, -2.9999999E7, 2.9999999E7);
    attackStrengthTicker++;
    itemSwapTicker++;
    if (!ItemStack::matches(lastItemInMainHand, mainHandItem())) {
        if (!ItemStack::isSameItem(lastItemInMainHand, mainHandItem())) resetAttackStrengthTicker();
        lastItemInMainHand = mainHandItem();
    }
    static const int32_t kTurtleHelmet = items::byName("minecraft:turtle_helmet").value_or(-1);
    if (!isEyeInFluid(false) && isEquipped(kTurtleHelmet)) // turtleHelmetTick
        addEffect(MobEffectInstance(gen::mob_effect::WATER_BREATHING, 200, 0, false, false, true));
    cooldowns.tick();
    updatePlayerPose();
    // ServerPlayer.doTick
    if (!containerMenu->stillValid(*this)) closeContainer();
    foodData.tick(*this);
    if (health() != lastSentHealth || lastSentFood != foodData.foodLevel || (foodData.saturationLevel == 0.0f) != lastFoodSaturationZero) {
        Packet p(packets::play_cb::SET_HEALTH);
        p.writeFloat(health());
        p.writeVarInt(foodData.foodLevel);
        p.writeFloat(foodData.saturationLevel);
        connection().send(p);
        lastSentHealth = health();
        lastSentFood = foodData.foodLevel;
        lastFoodSaturationZero = foodData.saturationLevel == 0.0f;
    }
    if (totalExperience != lastSentExp) {
        lastSentExp = totalExperience;
        Packet p(packets::play_cb::SET_EXPERIENCE);
        p.writeFloat(experienceProgress);
        p.writeVarInt(experienceLevel);
        p.writeVarInt(totalExperience);
        connection().send(p);
    }
}

void ServerPlayer::travel(ServerLevel& level, Vec3 input) {
    // (isPassenger: plain LivingEntity.travel)
    if (isSwimming()) {
        double lookAngleY = -mth::sin(xRot * static_cast<float>(3.141592653589793 / 180.0)); // getLookAngle().y
        double multiplier = lookAngleY < -0.2 ? 0.085 : 0.06;
        BlockPos above{static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y + 1.0 - 0.1)), static_cast<int>(std::floor(z))};
        if (lookAngleY <= 0.0 || jumping || !fluids::stateOf(level.getBlockState(above)).isEmpty()) vy += (lookAngleY - vy) * multiplier;
    }
    if (flying) {
        double originalMovementY = vy;
        LivingEntity::travel(level, input);
        vy = originalMovementY * 0.6;
    } else {
        LivingEntity::travel(level, input);
    }
}

float ServerPlayer::flyingSpeed() const {
    constexpr float kFlyingSpeed = 0.05f; // Abilities.flyingSpeed (not changeable yet)
    if (flying) return isSprinting() ? kFlyingSpeed * 2.0f : kFlyingSpeed; // (&& !isPassenger)
    return isSprinting() ? 0.025999999f : 0.02f;
}

Vec3 ServerPlayer::maybeBackOffFromEdge(ServerLevel& level, Vec3 delta, MoverType type) {
    float maxDownStep = maxUpStep();
    AABB box = boundingBox();
    auto canFallAtLeast = [&](double dx, double dz, double minHeight) {
        return !collides(level, AABB{box.minX + 1.0E-7 + dx, box.minY - minHeight - 1.0E-7, box.minZ + 1.0E-7 + dz, box.maxX - 1.0E-7 + dx,
                                     box.minY, box.maxZ - 1.0E-7 + dz});
    };
    bool aboveGround = onGround || (fallDistance < maxDownStep && !canFallAtLeast(0.0, 0.0, maxDownStep - fallDistance));
    if (flying || delta.y > 0.0 || (type != MoverType::Self && type != MoverType::Player) || !isShiftKeyDown() || !aboveGround) return delta;
    double deltaX = delta.x, deltaZ = delta.z;
    double stepX = (deltaX > 0 ? 1.0 : deltaX < 0 ? -1.0 : 0.0) * 0.05, stepZ = (deltaZ > 0 ? 1.0 : deltaZ < 0 ? -1.0 : 0.0) * 0.05;
    for (; deltaX != 0.0 && canFallAtLeast(deltaX, 0.0, maxDownStep); deltaX -= stepX) {
        if (std::abs(deltaX) <= 0.05) {
            deltaX = 0.0;
            break;
        }
    }
    while (deltaZ != 0.0 && canFallAtLeast(0.0, deltaZ, maxDownStep)) {
        if (std::abs(deltaZ) <= 0.05) {
            deltaZ = 0.0;
            break;
        }
        deltaZ -= stepZ;
    }
    while (deltaX != 0.0 && deltaZ != 0.0 && canFallAtLeast(deltaX, deltaZ, maxDownStep)) {
        deltaX = std::abs(deltaX) <= 0.05 ? 0.0 : deltaX - stepX;
        deltaZ = std::abs(deltaZ) <= 0.05 ? 0.0 : deltaZ - stepZ;
    }
    return {deltaX, delta.y, deltaZ};
}

void ServerPlayer::playStepSound(ServerLevel& level, BlockPos pos, BlockStateId state) {
    if (isInWater()) {
        waterSwimSound(level);
        playMuffledStepSound(level, state);
        return;
    }
    BlockPos primary = primaryStepSoundBlockPos(level, pos);
    if (primary == pos) {
        Entity::playStepSound(level, pos, state);
        return;
    }
    BlockStateId primaryState = level.getBlockState(primary);
    if (blocks::stateHasTag(primaryState, "minecraft:combination_step_sound_blocks")) playCombinationStepSounds(level, primaryState, state);
    else Entity::playStepSound(level, primary, primaryState);
}

void ServerPlayer::aiStep(ServerLevel& lvl) {
    // Player.aiStep
    // ServerPlayer.tickRegeneration: on peaceful, health, saturation and food come back by themselves
    if (lvl.difficulty == 0 && lvl.gameRules().getBool(GameRules::NaturalHealthRegeneration)) {
        if (tickCount % 20 == 0) {
            if (health() < maxHealth()) heal(1.0f);
            if (foodData.saturationLevel < 20.0f) foodData.saturationLevel += 1.0f;
        }
        if (tickCount % 10 == 0 && foodData.needsFood()) foodData.foodLevel++;
    }
    // TODO: inventory.tick (items' inventoryTick: maps, compasses, ...).
    LivingEntity::aiStep(lvl);
    yHeadRot_ = yRot;
    speed = static_cast<float>(attributeValue(gen::attribute::MOVEMENT_SPEED)); // setSpeed
    if (health() > 0.0f && !isSpectator()) {
        AABB area = boundingBox().inflate(1.0, 0.5, 1.0);
        std::vector<ExperienceOrb*> orbs;
        for (Entity* e : lvl.entitiesIn<Entity>(area)) { // (other players: touching them does nothing)
            if (auto* orb = dynamic_cast<ExperienceOrb*>(e)) orbs.push_back(orb);
            else if (!e->removed) touch(*e);
        }
        if (!orbs.empty()) touch(*orbs[std::uniform_int_distribution<size_t>(0, orbs.size() - 1)(lvl.random())]);
    }
}

void ServerPlayer::checkMovementStatistics(ServerLevel& level, double dx, double dy, double dz) {
    // (No passengers yet. The statistics themselves aren't kept: only the exhaustion.)
    if (dx == 0.0 && dy == 0.0 && dz == 0.0) return; // didNotMove
    auto cm = [](double d) { return static_cast<int>(std::floor(static_cast<float>(d) * 100.0f + 0.5f)); }; // Math.round(float * 100)
    double horizontal = std::sqrt(dx * dx + dz * dz), all = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (isSwimming() || isEyeInFluid(false)) { // swimming, walking under water
        int distance = cm(all);
        if (distance > 0) causeFoodExhaustion(0.01f * static_cast<float>(distance) * 0.01f);
    } else if (isInWater()) { // walking on water
        int distance = cm(horizontal);
        if (distance > 0) causeFoodExhaustion(0.01f * static_cast<float>(distance) * 0.01f);
    } else if (onClimbable(level)) {
    } else if (onGround) { // sprinting (walking and crouching cost nothing)
        int distance = cm(horizontal);
        if (distance > 0 && isSprinting()) causeFoodExhaustion(0.1f * static_cast<float>(distance) * 0.01f);
    }
}

void ServerPlayer::handleExtraItemsCreatedOnUse(const ItemStack& extra) {
    ItemStack stack = extra;
    if (!inventory.add(stack)) drop(stack, false);
}

void ServerPlayer::completeUsingItem(ServerLevel& level) {
    if (useItem().isEmpty() || !isUsingItem()) return;
    Packet p(packets::play_cb::ENTITY_EVENT);
    p.writeInt(id());
    p.writeByte(9); // USE_ITEM_COMPLETE
    connection().send(p);
    LivingEntity::completeUsingItem(level);
}

void ServerPlayer::touch(Entity& entity) {
    ServerLevel& lvl = level();
    if (auto* orb = dynamic_cast<ExperienceOrb*>(&entity)) { // ExperienceOrb.playerTouch
        if (takeXpDelay != 0) return;
        takeXpDelay = 2;
        Packet take(packets::play_cb::TAKE_ITEM_ENTITY); // Player.take: to the orb's trackers
        take.writeVarInt(orb->id());
        take.writeVarInt(id());
        take.writeVarInt(1);
        lvl.sendToTrackingPlayers(*orb, take);
        orb->playerTouch(lvl, *this);
    } else if (auto* item = dynamic_cast<ItemEntity*>(&entity)) {
        // ItemEntity.playerTouch: the inventory takes from the entity's own stack, in place.
        // Inventory.add is only true once all of it fit (a creative player's leftover is deleted),
        // so a partial pickup sends nothing: no take packet, no entity data.
        if (item->pickupDelay != 0 || (item->target && !(*item->target == profile().id))) return;
        int orgCount = item->item.count;
        bool added = inventory.add(item->item);
        if (!added && hasInfiniteMaterials()) item->item = {}, added = true;
        if (!added) return;
        Packet take(packets::play_cb::TAKE_ITEM_ENTITY); // Player.take: to the item's trackers
        take.writeVarInt(item->id());
        take.writeVarInt(id());
        take.writeVarInt(orgCount);
        lvl.sendToTrackingPlayers(*item, take);
        if (item->item.isEmpty()) item->removed = true;
    }
}

bool ServerPlayer::canFitWhen(int pose) {
    // Player.canPlayerFitWithinBlocksAndEntitiesWhen
    EntityDimensions d = dimensionsFor(pose);
    double w = d.width / 2.0f;
    AABB box = AABB{x - w, y, z - w, x + w, y + d.height, z + w}.inflate(-1.0E-7, -1.0E-7, -1.0E-7);
    return !collides(level(), box);
}

void ServerPlayer::updatePlayerPose() {
    if (!canFitWhen(gen::pose::SWIMMING)) return;
    int desired = isSleeping()      ? gen::pose::SLEEPING
                  : isSwimming()    ? gen::pose::SWIMMING
                  : isFallFlying()  ? gen::pose::FALL_FLYING
                  // TODO: SPIN_ATTACK (riptide)
                  : isShiftKeyDown() && !flying ? gen::pose::CROUCHING
                                                : gen::pose::STANDING;
    int actual = isSpectator() || canFitWhen(desired) ? desired : canFitWhen(gen::pose::CROUCHING) ? gen::pose::CROUCHING : gen::pose::SWIMMING;
    if (actual != pose()) setPose(actual);
}

ServerPlayer::~ServerPlayer() = default;

void ServerPlayer::openMenu(std::unique_ptr<AbstractContainerMenu> menu, int menuType, const nbt::Tag& title) {
    if (containerMenu != inventoryMenu.get()) closeContainer();
    Packet p(packets::play_cb::OPEN_SCREEN);
    p.writeVarInt(menu->containerId);
    p.writeVarInt(menuType);
    nbt::writeNetwork(p, title);
    connection().send(p);
    menu->setSynchronizer(connection()); // initMenu
    openMenu_ = std::move(menu);
    containerMenu = openMenu_.get();
}

void ServerPlayer::closeContainer() {
    Packet p(packets::play_cb::CONTAINER_CLOSE);
    p.writeVarInt(containerMenu->containerId);
    connection().send(p);
    doCloseContainer();
}

void ServerPlayer::doCloseContainer() {
    containerMenu->removed(*this);
    if (containerMenu != inventoryMenu.get()) inventoryMenu->transferState(*containerMenu);
    containerMenu = inventoryMenu.get();
    openMenu_.reset();
}

bool ServerPlayer::isWithinBlockInteractionRange(BlockPos pos, double buffer) const {
    // Distance from the eyes to the block's bounding box, squared.
    auto axisDist = [](double v, int lo) { return v < lo ? lo - v : v > lo + 1 ? v - (lo + 1) : 0.0; };
    double dx = axisDist(x, pos.x), dy = axisDist(eyeY(), pos.y), dz = axisDist(z, pos.z);
    double range = blockInteractionRange() + buffer;
    return dx * dx + dy * dy + dz * dz < range * range;
}

ItemEntity* ServerPlayer::drop(ItemStack stack, bool thrownFromHand) {
    if (stack.isEmpty()) return nullptr;
    ServerLevel& lvl = level();
    auto& rng = lvl.random();
    std::uniform_real_distribution<float> f(0.0f, 1.0f);
    auto item = std::make_unique<ItemEntity>(lvl.nextEntityId(), UUID::random(), x, eyeY() - 0.3f, z, std::move(stack));
    item->pickupDelay = 40;
    if (thrownFromHand) item->thrower = profile_.id;
    constexpr float kDeg = 3.14159265358979323846f / 180.0f;
    float sinX = std::sin(xRot * kDeg), cosX = std::cos(xRot * kDeg);
    float sinY = std::sin(yRot * kDeg), cosY = std::cos(yRot * kDeg);
    float dir = f(rng) * 6.2831855f;
    float pow2 = 0.02f * f(rng);
    item->vx = -sinY * cosX * 0.3f + std::cos(dir) * pow2;
    item->vy = -sinX * 0.3f + 0.1f + (f(rng) - f(rng)) * 0.1f;
    item->vz = cosY * cosX * 0.3f + std::sin(dir) * pow2;
    return lvl.addFreshEntity(std::move(item));
}

int ServerPlayer::effectiveViewDistance(int serverViewDistance) const {
    return std::clamp(clientInfo.viewDistance, 2, serverViewDistance);
}

namespace {
// ChunkTrackingView.isWithinDistance (without neighbours).
bool withinDistance(ChunkPos center, int viewDistance, int x, int z) {
    long dx = std::max(0, std::abs(x - center.x) - 1);
    long dz = std::max(0, std::abs(z - center.z) - 1);
    return dx * dx + dz * dz < static_cast<long>(viewDistance) * viewDistance;
}
} // namespace

void ServerPlayer::updateChunkTracking(int serverViewDistance) {
    ChunkPos center = chunkPosition();
    int view = effectiveViewDistance(serverViewDistance);
    if (trackingStarted_ && center == lastCenter_ && view == lastViewDistance_) return;

    if (!trackingStarted_ || !(center == lastCenter_)) {
        Packet p(packets::play_cb::SET_CHUNK_CACHE_CENTER);
        p.writeVarInt(center.x);
        p.writeVarInt(center.z);
        connection_->send(p);
    }

    // Drop chunks that left the view.
    for (auto it = tracked_.begin(); it != tracked_.end();) {
        ChunkPos pos{static_cast<int32_t>(*it & 0xffffffff), static_cast<int32_t>(*it >> 32)};
        if (withinDistance(center, view, pos.x, pos.z)) {
            ++it;
            continue;
        }
        if (!chunkSender_.dropPending(pos)) {
            Packet p(packets::play_cb::FORGET_LEVEL_CHUNK);
            p.writeLong(pos.pack());
            connection_->send(p);
        }
        it = tracked_.erase(it);
    }
    // Start tracking chunks that entered the view.
    for (int x = center.x - view - 1; x <= center.x + view + 1; x++) {
        for (int z = center.z - view - 1; z <= center.z + view + 1; z++) {
            if (!withinDistance(center, view, x, z)) continue;
            ChunkPos pos{x, z};
            if (tracked_.insert(pos.pack()).second) chunkSender_.markPending(pos);
        }
    }
    trackingStarted_ = true;
    lastCenter_ = center;
    lastViewDistance_ = view;
}

void ServerPlayer::dropChunkTracking() {
    for (int64_t packed : tracked_) chunkSender_.dropPending({static_cast<int32_t>(packed & 0xffffffff), static_cast<int32_t>(packed >> 32)});
    tracked_.clear();
    trackingStarted_ = false;
}

} // namespace mc

// ---------------------------------------------------------------- mob effects and attributes

namespace mc {

void ServerPlayer::onEffectAdded(const MobEffectInstance& effect, const Entity* source) {
    LivingEntity::onEffectAdded(effect, source);
    Packet p(packets::play_cb::UPDATE_MOB_EFFECT);
    p.writeVarInt(id());
    effect.writeUpdatePacket(p, true);
    connection().send(p);
    // TODO: levitation start (advancements)
}

void ServerPlayer::onEffectUpdated(const MobEffectInstance& effect, bool doRefreshAttributes, const Entity* source) {
    LivingEntity::onEffectUpdated(effect, doRefreshAttributes, source);
    Packet p(packets::play_cb::UPDATE_MOB_EFFECT);
    p.writeVarInt(id());
    effect.writeUpdatePacket(p, false);
    connection().send(p);
}

void ServerPlayer::onEffectsRemoved(const std::vector<MobEffectInstance>& effects) {
    LivingEntity::onEffectsRemoved(effects);
    for (const auto& e : effects) {
        Packet p(packets::play_cb::REMOVE_MOB_EFFECT);
        p.writeVarInt(id());
        p.writeVarInt(e.effect);
        connection().send(p);
    }
}

int ServerPlayer::xpNeededForNextLevel() const {
    if (experienceLevel >= 30) return 112 + (experienceLevel - 30) * 9;
    return experienceLevel >= 15 ? 37 + (experienceLevel - 15) * 5 : 7 + experienceLevel * 2;
}

void ServerPlayer::giveExperiencePoints(int amount) {
    if (amount == 0) return;
    setScore(score() + amount); // Player.increaseScore
    experienceProgress += static_cast<float>(amount) / static_cast<float>(xpNeededForNextLevel());
    totalExperience = static_cast<int>(std::clamp<int64_t>(int64_t{totalExperience} + amount, 0, INT32_MAX));
    while (experienceProgress < 0.0f) {
        float remaining = experienceProgress * static_cast<float>(xpNeededForNextLevel());
        if (experienceLevel > 0) {
            giveExperienceLevels(-1);
            experienceProgress = 1.0f + remaining / static_cast<float>(xpNeededForNextLevel());
        } else {
            giveExperienceLevels(-1);
            experienceProgress = 0.0f;
        }
    }
    while (experienceProgress >= 1.0f) {
        experienceProgress = (experienceProgress - 1.0f) * static_cast<float>(xpNeededForNextLevel());
        giveExperienceLevels(1);
        experienceProgress /= static_cast<float>(xpNeededForNextLevel());
    }
    lastSentExp = -1;
}

void ServerPlayer::giveExperienceLevels(int amount) {
    if (amount == 0) return;
    experienceLevel = static_cast<int>(std::clamp<int64_t>(int64_t{experienceLevel} + amount, INT32_MIN, INT32_MAX));
    if (experienceLevel < 0) {
        experienceLevel = 0;
        experienceProgress = 0.0f;
        totalExperience = 0;
    }
    if (amount > 0 && experienceLevel % 5 == 0 && static_cast<float>(lastLevelUpTime) < static_cast<float>(gameTicks) - 100.0f) {
        float volume = experienceLevel > 30 ? 1.0f : static_cast<float>(experienceLevel) / 30.0f;
        static const int32_t kLevelUp = registries::id("minecraft:sound_event", "minecraft:entity.player.levelup").value_or(-1);
        level().playSound(-1, x, y, z, kLevelUp, 7 /* SoundSource.PLAYERS */, volume * 0.75f, 1.0f);
        lastLevelUpTime = static_cast<int64_t>(gameTicks);
    }
    lastSentExp = -1;
}

} // namespace mc

// ---------------------------------------------------------------- damage, death, respawn

namespace mc {

ItemEntity* ServerPlayer::dropRandomly(ItemStack stack) {
    if (stack.isEmpty()) return nullptr;
    ServerLevel& lvl = level();
    auto& rng = lvl.random();
    std::uniform_real_distribution<float> f(0.0f, 1.0f);
    auto item = std::make_unique<ItemEntity>(lvl.nextEntityId(), UUID::random(), x, eyeY() - 0.3f, z, std::move(stack));
    item->pickupDelay = 40;
    float pow = f(rng) * 0.5f, dir = f(rng) * 6.2831855f;
    item->vx = -std::sin(dir) * pow;
    item->vy = 0.2f;
    item->vz = std::cos(dir) * pow;
    return lvl.addFreshEntity(std::move(item));
}

bool ServerPlayer::isInvulnerableTo(ServerLevel& lvl, const DamageSource& source) const {
    if (LivingEntity::isInvulnerableTo(lvl, source)) return true;
    const GameRules& rules = const_cast<ServerLevel&>(lvl).gameRules(); // Player.isInvulnerableTo
    if (source.isTag("minecraft:is_drowning") && !rules.getBool(GameRules::DrowningDamage)) return true;
    if (source.isTag("minecraft:is_fall") && !rules.getBool(GameRules::FallDamage)) return true;
    if (source.isTag("minecraft:is_fire") && !rules.getBool(GameRules::FireDamage)) return true;
    if (source.isTag("minecraft:is_freezing") && !rules.getBool(GameRules::FreezeDamage)) return true;
    return game && !game->hasClientLoaded(); // ServerPlayer (no dimension changes yet)
}

bool ServerPlayer::canHarmPlayer(const ServerPlayer& /*target*/) const { return const_cast<ServerPlayer*>(this)->level().gameRules().getBool(GameRules::Pvp); }

bool ServerPlayer::hurt(ServerLevel& lvl, const DamageSource& source, float damage) {
    // ServerPlayer.hurtServer
    if (isInvulnerableTo(lvl, source)) return false;
    if (auto* attacker = dynamic_cast<ServerPlayer*>(source.entity()); attacker && !canHarmPlayer(*attacker)) return false;
    // TODO (6): an arrow's player owner
    // Player.hurtServer
    if (abilitiesInvulnerable() && !source.isTag("minecraft:bypasses_invulnerability")) return false;
    noActionTime = 0;
    if (isDeadOrDying()) return false;
    // (removeEntitiesOnShoulder: no parrots yet)
    if (source.scalesWithDifficulty()) {
        if (lvl.difficulty == 0) damage = 0.0f;
        if (lvl.difficulty == 1) damage = std::min(damage / 2.0f + 1.0f, damage);
        if (lvl.difficulty == 3) damage = damage * 3.0f / 2.0f;
    }
    return damage != 0.0f && LivingEntity::hurt(lvl, source, damage);
}

void ServerPlayer::actuallyHurt(ServerLevel& lvl, const DamageSource& source, float damage) {
    // Player.actuallyHurt
    if (isInvulnerableTo(lvl, source)) return;
    damage = damageAfterArmorAbsorb(lvl, source, damage);
    damage = damageAfterMagicAbsorb(lvl, source, damage);
    float afterAbsorption = std::max(damage - absorptionAmount(), 0.0f);
    setAbsorptionAmount(absorptionAmount() - (damage - afterAbsorption));
    if (afterAbsorption != 0.0f) {
        causeFoodExhaustion(source.foodExhaustion());
        combatTracker().recordDamage(lvl, source, afterAbsorption);
        setHealth(health() - afterAbsorption);
    }
}

void ServerPlayer::hurtArmor(ServerLevel& lvl, const DamageSource& source, float damage) {
    doHurtEquipment(lvl, source, damage, {EquipmentSlot::Feet, EquipmentSlot::Legs, EquipmentSlot::Chest, EquipmentSlot::Head});
}

void ServerPlayer::hurtHelmet(ServerLevel& lvl, const DamageSource& source, float damage) { doHurtEquipment(lvl, source, damage, {EquipmentSlot::Head}); }

std::string_view ServerPlayer::hurtSound(const DamageSource& source) const {
    switch (source.type().effects) { // DamageEffects.sound
    case DamageTypeInfo::Effects::Hurt:
    case DamageTypeInfo::Effects::Thorns: return "minecraft:entity.player.hurt";
    case DamageTypeInfo::Effects::Drowning: return "minecraft:entity.player.hurt_drown";
    case DamageTypeInfo::Effects::Burning: return "minecraft:entity.player.hurt_on_fire";
    case DamageTypeInfo::Effects::Poking: return "minecraft:entity.player.hurt_sweet_berry_bush";
    case DamageTypeInfo::Effects::Freezing: return "minecraft:entity.player.hurt_freeze";
    }
    return "minecraft:entity.player.hurt";
}

void ServerPlayer::checkFallDamage(ServerLevel& lvl, double ya, bool onGround, BlockStateId onState, BlockPos pos) {
    if (spawnExtraParticlesOnFall && onGround && fallDistance > 0.0) {
        int particles = static_cast<int>(std::clamp(50.0 * fallDistance, 0.0, 200.0));
        ByteWriter options; // BlockParticleOption
        options.writeVarInt(static_cast<int32_t>(onState));
        lvl.sendParticles("minecraft:block", pos.x + 0.5, pos.y + 1.0, pos.z + 0.5, particles, 0.3f, 0.3f, 0.3f, 0.15f, std::move(options.data()));
        spawnExtraParticlesOnFall = false;
    }
    LivingEntity::checkFallDamage(lvl, ya, onGround, onState, pos);
}

bool ServerPlayer::causeFallDamage(ServerLevel& lvl, double fallDistance, float damageModifier, const DamageSource& source) {
    if (mayfly()) return false; // Player.causeFallDamage
    return LivingEntity::causeFallDamage(lvl, fallDistance, damageModifier, source);
}

void ServerPlayer::onEnterCombat() {
    connection().send(Packet(packets::play_cb::PLAYER_COMBAT_ENTER));
}

void ServerPlayer::onLeaveCombat() {
    Packet p(packets::play_cb::PLAYER_COMBAT_END);
    p.writeVarInt(combatTracker().getCombatDuration());
    connection().send(p);
}

void ServerPlayer::dropEquipment(ServerLevel& lvl) {
    // Player.dropEquipment: unless keepInventory, vanishing items go and the rest is scattered
    if (lvl.gameRules().getBool(GameRules::KeepInventory)) return;
    for (int i = 0; i < Inventory::kMainSize + 5; i++) { // destroyVanishingCursedItems
        ItemStack& stack = inventory.slot(i);
        if (!stack.isEmpty() && enchantments::hasEffect(stack, "minecraft:prevent_equipment_drop")) stack = {};
    }
    for (int i = 0; i < Inventory::kMainSize; i++) // Inventory.dropAll: the main inventory...
        if (!inventory.item(i).isEmpty()) dropRandomly(std::exchange(inventory.item(i), {}));
    for (EquipmentSlot slot : {EquipmentSlot::OffHand, EquipmentSlot::Feet, EquipmentSlot::Legs, EquipmentSlot::Chest, EquipmentSlot::Head})
        if (!inventory.equipment(slot).isEmpty()) dropRandomly(std::exchange(inventory.equipment(slot), {})); // ...then EntityEquipment
}

int ServerPlayer::baseExperienceReward(ServerLevel& lvl) const {
    return !lvl.gameRules().getBool(GameRules::KeepInventory) && !isSpectator() ? std::min(experienceLevel * 7, 100) : 0;
}

void ServerPlayer::die(ServerLevel& lvl, const DamageSource& source) {
    // ServerPlayer.die (it doesn't go through LivingEntity.die)
    bool showDeathMessage = lvl.gameRules().getBool(GameRules::ShowDeathMessages);
    Component message = showDeathMessage ? combatTracker().getDeathMessage(lvl) : Component::empty();
    Packet kill(packets::play_cb::PLAYER_COMBAT_KILL);
    kill.writeVarInt(id());
    nbt::writeNetwork(kill, message.toNbt());
    connection().send(kill);
    if (showDeathMessage && lvl.broadcastSystemMessage) lvl.broadcastSystemMessage(message); // (no teams)
    // (removeEntitiesOnShoulder; forgive_dead_players: neutral mobs, with mobs)
    if (!isSpectator()) dropAllDeathLoot(lvl, source);
    // (scoreboard death counts, the killer's kill score, wither roses)
    broadcastEntityEvent(lvl, 3);
    remainingFireTicks = std::min(0, remainingFireTicks); // clearFire
    entityData.setInt(gen::entity_data::Entity::DATA_TICKS_FROZEN, 0);
    setSharedFlagOnFire(false);
    combatTracker().recheckStatus();
    lastDeathLocation = {std::string(lvl.dimension()), BlockPos{static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z))}};
    if (game) game->markClientUnloadedAfterDeath();
}

void ServerPlayer::removeFromLevel(ServerLevel& lvl) {
    // Entity.remove(KILLED): the level forgets it (ServerLevel.players, ChunkMap)...
    removed = true;
    if (lvl.onEntityRemoved) lvl.onEntityRemoved(*this);
    dropChunkTracking(); // (ChunkMap.removeEntity)
    // ...and Player.remove: the crafting grid and an open menu are emptied
    inventoryMenu->removed(*this);
    if (containerMenu != inventoryMenu.get()) doCloseContainer();
}

ServerPlayer::RespawnTarget ServerPlayer::findRespawnPositionAndUseSpawnBlock(bool consumeSpawnBlock) {
    ServerLevel& lvl = level();
    const auto& spawn = lvl.spawn();
    // TeleportTransition.createDefault / missingRespawnBlock: the world spawn, adjusted
    auto worldSpawn = [&](bool missing) {
        BlockPos at = lvl.findPlayerSpawn({spawn.x, spawn.y, spawn.z}); // adjustSpawnLocation
        return RespawnTarget{{at.x + 0.5, static_cast<double>(at.y), at.z + 0.5}, spawn.yaw, spawn.pitch, missing};
    };
    if (!respawn || respawn->dimension != lvl.dimension()) return worldSpawn(false); // (one dimension so far)
    // findRespawnAndUseSpawnBlock
    BlockPos pos = respawn->pos;
    BlockStateId state = lvl.getBlockState(pos);
    uint32_t block = blocks::blockOf(state);
    auto lookingAt = [&](Vec3 p) { // RespawnPosAngle.of: facing the block
        double lx = pos.x + 0.5 - p.x, ly = pos.y - p.y, lz = pos.z + 0.5 - p.z;
        double len = std::sqrt(lx * lx + ly * ly + lz * lz);
        float yaw = static_cast<float>(std::atan2(lz / len, lx / len) * 57.2957763671875 - 90.0);
        yaw = std::fmod(yaw, 360.0f);
        if (yaw >= 180.0f) yaw -= 360.0f;
        if (yaw < -180.0f) yaw += 360.0f;
        return RespawnTarget{p, yaw, 0.0f, false};
    };
    // A respawn anchor only works where EnvironmentAttributes.RESPAWN_ANCHOR_WORKS (not the overworld).
    // TODO: with other dimensions.
    if (blocks::isInstance(block, "BedBlock")) { // (the overworld's bed rule always lets beds set the spawn)
        Direction facing = direction::byName(blocks::getValue(state, "facing").value_or("north"));
        if (auto p = dismount::bedStandUpPosition(lvl, pos, facing, respawn->yaw)) return lookingAt(*p);
        return worldSpawn(true);
    }
    if (respawn->forced) { // isPossibleToRespawnInThis: not solid, not a liquid, here and above
        auto possible = [&](BlockStateId s) { return !blocks::isSolid(s) && !blocks::hasFluid(s); };
        if (possible(state) && possible(lvl.getBlockState(pos.above())))
            return {{pos.x + 0.5, pos.y + 0.1, pos.z + 0.5}, respawn->yaw, respawn->pitch, false};
    }
    (void)consumeSpawnBlock;
    return worldSpawn(true);
}

void ServerPlayer::restoreFrom(ServerPlayer& old, bool restoreAll) {
    chatSession = old.chatSession;
    gameMode = old.gameMode;
    flying = old.flying && abilitiesInvulnerable(); // (onUpdateAbilities)
    attributes().assignBaseValues(old.attributes());
    if (restoreAll) {
        attributes().assignPermanentModifiers(old.attributes());
        setHealth(old.health());
        foodData = old.foodData;
        for (const auto& [id, effect] : old.activeEffects()) addEffect(MobEffectInstance::detailsOf(effect));
    } else {
        setHealth(maxHealth());
    }
    if (restoreAll || level().gameRules().getBool(GameRules::KeepInventory) || old.isSpectator()) { // transferInventoryXpAndScore
        inventory = old.inventory;
        experienceLevel = old.experienceLevel;
        totalExperience = old.totalExperience;
        experienceProgress = old.experienceProgress;
        setScore(old.score());
    }
    enchantmentSeed = old.enchantmentSeed;
    enderChest = old.enderChest;
    entityData.setByte(gen::entity_data::Avatar::DATA_PLAYER_MODE_CUSTOMISATION,
                       old.entityData.getByte(gen::entity_data::Avatar::DATA_PLAYER_MODE_CUSTOMISATION));
    lastSentExp = -1;
    lastSentHealth = -1.0f;
    lastSentFood = -1;
    // chunkTrackingView: the client keeps its chunks
    chunkSender_ = old.chunkSender_;
    tracked_ = old.tracked_;
    trackingStarted_ = old.trackingStarted_;
    lastCenter_ = old.lastCenter_;
    lastViewDistance_ = old.lastViewDistance_;
    lastDeathLocation = old.lastDeathLocation;
    savedTag = old.savedTag; // (the fields we pass through)
    latencyMs = old.latencyMs;
    gameTicks = old.gameTicks;
}

} // namespace mc
