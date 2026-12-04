#pragma once

#include <array>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

#include "network/chat/signed_chat.hpp"
#include "server/level/server_level.hpp"
#include "util/uuid.hpp"
#include "world/entity/living_entity.hpp"
#include "world/item/item_cooldowns.hpp"
#include "world/food/food_data.hpp"
#include "world/entity/player/inventory.hpp"
#include "world/inventory/menus.hpp"

namespace mc {

class Connection;
class ServerGamePacketListener;

// com.mojang.authlib.properties.Property: the session server's signed profile data (textures).
struct ProfileProperty {
    std::string name, value;
    std::optional<std::string> signature;
};

struct GameProfile {
    UUID id;
    std::string name;
    std::vector<ProfileProperty> properties; // (online mode: the skin)
};

// ByteBufCodecs.GAME_PROFILE_PROPERTIES: the profile's properties (name, value, optional signature).
void writeProfileProperties(ByteWriter& out, const GameProfile& profile);

enum class GameType : int { Survival = 0, Creative = 1, Adventure = 2, Spectator = 3 };
GameType gameTypeByName(std::string_view name, GameType fallback);

struct ClientInformation {
    std::string language = "en_us";
    int viewDistance = 2;
    int chatVisibility = 0;
    bool chatColors = true;
    int modelCustomisation = 0;
    int mainHand = 1;
    bool textFiltering = false;
    bool allowsListing = false;
    int particleStatus = 0;
};

// Port of PlayerChunkSender: rate-limited, client-acknowledged chunk batches.
class PlayerChunkSender {
public:
    void markPending(ChunkPos pos) { pending_.insert(pos.pack()); }
    bool isPending(ChunkPos pos) const { return pending_.contains(pos.pack()); }
    // Returns true if the chunk was still pending (never sent), false if the client has it.
    bool dropPending(ChunkPos pos) { return pending_.erase(pos.pack()) > 0; }
    void sendNextChunks(class ServerPlayer& player);
    void onBatchReceived(float desiredChunksPerTick);

private:
    std::unordered_set<int64_t> pending_;
    float desiredChunksPerTick_ = 9.0f;
    float batchQuota_ = 0.0f;
    int unacknowledgedBatches_ = 0;
    int maxUnacknowledgedBatches_ = 1;
};

// net.minecraft.server.level.ServerPlayer, with its Avatar and Player layers.
class ServerPlayer : public LivingEntity {
public:
    ServerPlayer(int entityId, GameProfile profile, ServerLevel& level, Connection& connection, ClientInformation info);
    ~ServerPlayer() override;
    bool disconnected = false; // ServerPlayer.hasDisconnected: items that would go back to the inventory drop

    const GameProfile& profile() const { return profile_; }
    ServerLevel& level() { return *level_; }
    Connection& connection() { return *connection_; }
    // Player.getDisplayName: the name, with a click that suggests /tell, a hover showing the
    // player and the name as insertion (no teams yet).
    Component displayName() const override;
    Component name() const override { return Component::literal(profile_.name); }
    // ServerPlayer.chatSession: the validated chat session (its key signs the player's chat).
    std::optional<chat::RemoteChatSession> chatSession;

    GameType gameMode = GameType::Survival;
    ClientInformation clientInfo;
    // ServerPlayer.updateOptions: the client's settings, and what other players see of them.
    void updateOptions(const ClientInformation& info);
    // Player.isEquipped: `item` worn in the slot its equippable component names.
    bool isEquipped(int32_t item);
    // ServerPlayer.teleportTo(x, y, z): a teleport packet, relative rotation and motion.
    void teleportTo(ServerLevel& level, double tx, double ty, double tz) override;
    void teleportRelative(ServerLevel& level, double dx, double dy, double dz) override;
    int latencyMs = 0;

    Inventory inventory;
    // Player.cooldowns (ServerItemCooldowns: the client hears of each start and end).
    ItemCooldowns cooldowns;
    // The inventory menu (container 0) and the menu currently shown (Player.containerMenu).
    std::unique_ptr<InventoryMenu> inventoryMenu;
    AbstractContainerMenu* containerMenu = nullptr;
    // Player.enderChestInventory ("EnderItems").
    SimpleContainer enderChest{27};
    // ServerPlayer.openMenu: closes what's open, shows `menu` (created for nextContainerId()).
    void openMenu(std::unique_ptr<AbstractContainerMenu> menu, int menuType, const nbt::Tag& title); // title: a text component
    int nextContainerId() { return containerCounter_ = containerCounter_ % 100 + 1; }
    // ServerPlayer.closeContainer (tells the client) / doCloseContainer (the client closed it).
    void closeContainer();
    void doCloseContainer();
    nbt::Compound savedTag; // players/data/<uuid>.dat as loaded, for fields we pass through
    bool flying = false;    // ServerboundPlayerAbilitiesPacket (only while the game mode allows it)

    // ServerPlayerGameMode block breaking state (ticks count ServerPlayerGameMode.gameTicks, from join).
    uint64_t gameTicks = 0;
    bool isDestroyingBlock = false;
    BlockPos destroyPos;
    Direction destroyDirection = Direction::Down;
    uint64_t destroyStartTick = 0;
    bool hasDelayedDestroy = false;
    BlockPos delayedDestroyPos;
    uint64_t delayedTickStart = 0;
    int lastSentDestroyStage = -1;
    int ackBlockChangesUpTo = -1;
    int dropSpam = 0; // ServerGamePacketListenerImpl.dropSpamThrottler

    ServerGamePacketListener* game = nullptr; // set by the listener

    // Player.sleepCounter (the bed is LivingEntity.getSleepingPos) and the spawn point
    // (ServerPlayer.RespawnConfig, saved as "respawn").
    int sleepCounter = 0;
    struct RespawnConfig {
        std::string dimension;
        BlockPos pos;
        float yaw = 0, pitch = 0;
        bool forced = false;
        bool samePosition(const RespawnConfig& o) const { return dimension == o.dimension && pos == o.pos; }
    };
    std::optional<RespawnConfig> respawn;

    // Experience (Player.experienceLevel, experienceProgress, totalExperience, ...).
    int experienceLevel = 0;
    float experienceProgress = 0;
    int totalExperience = 0;
    int enchantmentSeed = 0;
    int score() const { return entityData.getInt(gen::entity_data::Player::DATA_SCORE_ID); }
    void setScore(int score) { entityData.setInt(gen::entity_data::Player::DATA_SCORE_ID, score); }
    int takeXpDelay = 0;
    int64_t lastLevelUpTime = 0;
    int lastSentExp = -99999999;
    // What the client was last told by ClientboundSetHealthPacket (resetSentInfo: -1e8).
    float lastSentHealth = -1.0E8f;
    int lastSentFood = -99999999;
    bool lastFoodSaturationZero = true;
    FoodData foodData;
    // Player.isHurt: alive and below its maximum health (natural regeneration heals it).
    bool isHurt() const { return health() > 0.0f && health() < maxHealth(); }
    // Player.canEat: creative players and foods that can always be eaten, else only when hungry.
    bool canEat(bool canAlwaysEat) const { return abilitiesInvulnerable() || canAlwaysEat || foodData.needsFood(); }
    int xpNeededForNextLevel() const;
    void giveExperiencePoints(int amount);
    void giveExperienceLevels(int amount);

    // Player.drop / createItemStackToDrop: throws `stack` from eye height in the look direction.
    ItemEntity* drop(ItemStack stack, bool thrownFromHand);
    // createItemStackToDrop(stack, randomly=true, thrownFromHand=false): scattered (dying).
    ItemEntity* dropRandomly(ItemStack stack);

    // Damage and death (Player / ServerPlayer overrides).
    bool hurt(ServerLevel& level, const DamageSource& source, float amount) override;
    bool isInvulnerableTo(ServerLevel& level, const DamageSource& source) const override;
    void die(ServerLevel& level, const DamageSource& source) override;
    bool causeFallDamage(ServerLevel& level, double fallDistance, float damageModifier, const DamageSource& source) override;
    // ServerPlayer.checkFallDamage: after a mace smash on the ground, a burst of the block landed on
    void checkFallDamage(ServerLevel& level, double ya, bool onGround, BlockStateId onState, BlockPos pos) override;
    bool spawnExtraParticlesOnFall = false;
    void sendMotion(); // connection.send(new ClientboundSetEntityMotionPacket(this))
    FallSounds fallSounds() const override { return {"minecraft:entity.player.small_fall", "minecraft:entity.player.big_fall"}; }
    void onEnterCombat() override;
    void onLeaveCombat() override;
    // Abilities.invulnerable (GameType.updatePlayerAbilities: creative and spectator).
    bool abilitiesInvulnerable() const { return gameMode == GameType::Creative || gameMode == GameType::Spectator; }
    bool mayfly() const { return abilitiesInvulnerable(); }
    // Player.canHarmPlayer: the pvp game rule (no teams yet).
    bool canHarmPlayer(const ServerPlayer& target) const;
    // Player.causeFoodExhaustion (not for creative and spectator players).
    void causeFoodExhaustion(float exhaustion) {
        if (!abilitiesInvulnerable()) foodData.addExhaustion(exhaustion);
    }
    // ServerPlayer.jumpFromGround, as the move handler sees one: its exhaustion.
    void jumpFromGround() { causeFoodExhaustion(isSprinting() ? 0.2f : 0.05f); }
    // ServerPlayer.checkMovementStatistics: the exhaustion of moving (dx, dy, dz) in a move packet.
    void checkMovementStatistics(ServerLevel& level, double dx, double dy, double dz);
    // ServerPlayer.handleExtraItemsCreatedOnUse: into the inventory, else dropped.
    void handleExtraItemsCreatedOnUse(const ItemStack& extra) override;
    // ServerPlayer.completeUsingItem: the client is told first (entity event 9: finished using).
    void completeUsingItem(ServerLevel& level) override;
    // Player.lastDeathLocation (dimension and block), saved as "LastDeathLocation".
    std::optional<std::pair<std::string, BlockPos>> lastDeathLocation;
    // ServerPlayer.restoreFrom: what a respawned player (a new ServerPlayer for the same
    // connection) keeps from the old one.
    void restoreFrom(ServerPlayer& old, bool restoreAll);
    // ServerPlayer.findRespawnPositionAndUseSpawnBlock: the bed or charged respawn anchor (using a
    // charge), else the world spawn.
    struct RespawnTarget {
        Vec3 pos;
        float yaw, pitch;
        bool missingRespawnBlock;
    };
    RespawnTarget findRespawnPositionAndUseSpawnBlock(bool consumeSpawnBlock);
    // Entity.remove(KILLED) and Player.remove: leaves the level, its menus are emptied.
    void removeFromLevel(ServerLevel& level) override;

    // Entity: players are owned by the PlayerList and saved by player_data, not with chunks.
    void tick(ServerLevel& level) override; // ServerPlayer.tick: the level's entity tick
    nbt::Compound save() const override { return {}; }
    // ServerPlayer.doTick, from the connection's tick: Player.tick (LivingEntity.tick, the pose)
    // and what the client hears about itself.
    void doTick();
    // The saved Entity and LivingEntity fields (player_data adds the player's own).
    void saveEntityData(nbt::Compound& tag) const;
    void loadEntityData(const nbt::Compound& tag);

    EntityDimensions dimensionsFor(int pose) const override; // Avatar.POSES
    ItemStack& itemBySlot(EquipmentSlot slot) override { return inventory.equipment(slot); }
    void setSprinting(bool value) override; // LivingEntity.setSprinting: the speed modifier
    float absorptionAmount() const override { return entityData.getFloat(gen::entity_data::Player::DATA_PLAYER_ABSORPTION_ID); }
    bool isSpectator() const { return gameMode == GameType::Spectator; }
    // ServerPlayer.broadcastToPlayer: spectators are only seen by spectators (no cameras yet).
    bool broadcastToPlayer(const ServerPlayer& player) const override { return player.isSpectator() || !isSpectator(); }

    bool hasInfiniteMaterials() const override { return gameMode == GameType::Creative; }
    double blockInteractionRange() const { return attributeValue(gen::attribute::BLOCK_INTERACTION_RANGE); }
    // Player.isWithinBlockInteractionRange
    bool isWithinBlockInteractionRange(BlockPos pos, double buffer) const;

    // Melee (Player.attack, attackStrengthTicker, itemSwapTicker).
    int attackStrengthTicker = 0;
    int itemSwapTicker = 0;
    ItemStack lastItemInMainHand;
    Vec3 knownMovement; // ServerPlayer.lastKnownClientMovement: the last move packet's movement
    // getCurrentItemAttackStrengthDelay: ticks to a full-strength attack.
    float currentItemAttackStrengthDelay() const;
    float attackStrengthScale(float a) const; // getAttackStrengthScale
    // cannotAttackWithItem: the item's minimum_attack_charge isn't reached (allowing `tolerance` ticks).
    bool cannotAttackWithItem(const ItemStack& stack, int tolerance) const;
    void resetAttackStrengthTicker() { attackStrengthTicker = 0, itemSwapTicker = 0; }
    void swingAndResetAttackStrength(ServerLevel& level, int hand, const items::SwingAnimation& animation, bool sendToSwingingEntity) override;
    // Player.attack: a melee hit (crits, sweeps, knockback, the weapon's enchantments and wear).
    void attack(Entity& target);
    // Player.stabAttack: a spear's jab or charge hitting `target`.
    bool stabAttack(ServerLevel& level, EquipmentSlot slot, Entity& target, float damage, bool dealsDamage, bool dealsKnockback,
                    bool dismounts) override;
    void onAttack() override { attackStrengthTicker = 0; } // (resetOnlyAttackStrengthTicker)
    // isWithinAttackRange (the weapon's attack_range, else the interaction range) and
    // isWithinEntityInteractionRange: from the eyes to the box, with `buffer` to spare.
    bool isWithinAttackRange(const ItemStack& weapon, const AABB& box, double buffer) const;
    bool isWithinEntityInteractionRange(const AABB& box, double buffer) const;

    ChunkPos chunkPosition() const { return ChunkPos::ofBlock(x, z); }
    // True once the client has been sent this chunk (so it needs block updates for it).
    bool hasChunk(ChunkPos pos) const { return tracked_.contains(pos.pack()) && !chunkSender_.isPending(pos); }
    int effectiveViewDistance(int serverViewDistance) const;

    // ChunkMap.updateChunkTracking: diff the tracked area against the player's current view.
    void updateChunkTracking(int serverViewDistance);
    // ChunkMap.updatePlayerStatus(player, false): the player leaves the ChunkMap with an empty
    // view. (dropChunk sends no forget: a removed player isn't alive.) A respawned player starts
    // from this and is sent its whole view again.
    void dropChunkTracking();
    PlayerChunkSender& chunkSender() { return chunkSender_; }

    // Player: the client is authoritative over its falls (Entity.isClientAuthoritative). The
    // server still simulates the player's moves (MoveSimulationType.AUTHORITATIVE_SIDE_AND_SERVER):
    // aiStep's travel moves it, and the connection puts it back where its packets placed it.
    bool isLocalInstanceAuthoritative() const override { return false; }
    Vec3 knownMovementOf() const override { return knownMovement; } // ServerPlayer.lastKnownClientMovement
    Vec3 knownSpeed() const override { return knownMovement; }
    void makeStuckInBlock(Vec3 speedMultiplier) override {
        if (!flying) LivingEntity::makeStuckInBlock(speedMultiplier);
        tryResetCurrentImpulseContext();
    }
    bool onClimbable(ServerLevel& level) override { return !flying && !isSpectator() && LivingEntity::onClimbable(level); }

protected:
    void aiStep(ServerLevel& level) override; // Player.aiStep: touching items and orbs
    // Player.travel: swimming steers by the look; flying keeps 60% of the vertical speed.
    void travel(ServerLevel& level, Vec3 input) override;
    bool isAffectedByFluids() const override { return !flying; }
    float flyingSpeed() const override;
    // Player.maybeBackOffFromEdge: sneaking doesn't walk off edges.
    Vec3 maybeBackOffFromEdge(ServerLevel& level, Vec3 delta, MoverType type) override;
    // Player.playStepSound: muffled in water, carpets and snow over the block.
    void playStepSound(ServerLevel& level, BlockPos pos, BlockStateId state) override;
    std::string_view swimSound() const override { return "minecraft:entity.player.swim"; }
    void actuallyHurt(ServerLevel& level, const DamageSource& source, float amount) override;
    void hurtArmor(ServerLevel& level, const DamageSource& source, float amount) override;
    void hurtHelmet(ServerLevel& level, const DamageSource& source, float amount) override;
    std::string_view hurtSound(const DamageSource& source) const override;
    std::string_view deathSound() const override { return "minecraft:entity.player.death"; }
    void dropEquipment(ServerLevel& level) override;
    int baseExperienceReward(ServerLevel& level) const override;
    bool isAlwaysExperienceDropper() const override { return true; }

    int soundSource() const override { return 7; } // SoundSource.PLAYERS
    int soundExclusion() const override { return id(); } // Player.playSound: the client plays its own
    void internalSetAbsorptionAmount(float amount) override {
        entityData.setFloat(gen::entity_data::Player::DATA_PLAYER_ABSORPTION_ID, amount);
    }
    void onEffectAdded(const MobEffectInstance& effect, const Entity* source) override;
    void onEffectUpdated(const MobEffectInstance& effect, bool doRefreshAttributes, const Entity* source) override;
    void onEffectsRemoved(const std::vector<MobEffectInstance>& effects) override;
    // Player.blockUsingItem: an attacker with a shield-disabling weapon (an axe) disables it.
    void blockUsingItem(ServerLevel& level, LivingEntity& attacker, const DamageSource& source, float damage, bool fullyBlocked) override;

private:
    void updatePlayerAttributes();
    void updatePlayerPose();
    bool canFitWhen(int pose);
    void touch(Entity& entity);
    // Player.attack's parts.
    DamageSource createAttackSource(const ItemStack& weapon);
    void playServerSideSound(std::string_view sound);
    bool canCriticalAttack(const Entity& target);
    bool isSweepAttack(bool fullStrength, bool critical, bool knockback);
    void causeExtraKnockback(Entity& target, float knockback, Vec3 oldMovement);
    void doSweepAttack(Entity& target, float baseDamage, const DamageSource& source, float attackStrengthScale);
    void itemAttackInteraction(Entity& target, ItemStack& weapon, const DamageSource& source, bool applyToTarget);
    void damageStatsAndHearts(Entity& target, float oldHealth);
    float baseDamageScaleFactor() { float s = attackStrengthScale(0.5f); return 0.2f + s * s * 0.8f; }

    GameProfile profile_;
    ServerLevel* level_;
    Connection* connection_;
    PlayerChunkSender chunkSender_;
    std::unordered_set<int64_t> tracked_;
    bool trackingStarted_ = false;
    ChunkPos lastCenter_{};
    int lastViewDistance_ = 0;
    std::unique_ptr<AbstractContainerMenu> openMenu_; // containerMenu, unless that's the inventory
    int containerCounter_ = 0;
};

} // namespace mc
