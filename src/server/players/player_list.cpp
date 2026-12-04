#include "server/players/player_list.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "core/registries.hpp"
#include "generated/packet_ids.hpp"
#include "server/commands/commands.hpp"
#include "server/minecraft_server.hpp"
#include "server/network/listeners.hpp"
#include "server/players/player_data.hpp"
#include "util/mth.hpp"
#include "util/log.hpp"
#include "world/entity/experience_orb.hpp"
#include "world/item/crafting/recipes.hpp"
#include "world/level/block/entity/block_entity_components.hpp"
#include "world/level/block/redstone_blocks.hpp"

namespace mc {

namespace pk = packets::play_cb;

namespace {

int difficultyId(std::string_view name) {
    if (name == "peaceful") return 0;
    if (name == "easy") return 1;
    if (name == "normal") return 2;
    if (name == "hard") return 3;
    return 1;
}
} // namespace

ServerPlayer* PlayerList::getPlayer(const UUID& id) const {
    for (const auto& p : players_)
        if (p->profile().id == id) return p.get();
    return nullptr;
}

ServerPlayer* PlayerList::getPlayerByName(std::string_view name) const {
    for (const auto& p : players_) {
        const auto& n = p->profile().name;
        if (n.size() == name.size() && std::equal(n.begin(), n.end(), name.begin(), [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
            }))
            return p.get();
    }
    return nullptr;
}

std::optional<Component> PlayerList::canPlayerLogin(const GameProfile& profile) const {
    if (playerCount() >= server_.properties().maxPlayers && !getPlayer(profile.id))
        return Component::translatable("multiplayer.disconnect.server_full");
    return std::nullopt;
}

void PlayerList::broadcastChatMessage(const chat::PlayerChatMessage& message, ServerPlayer* sender, const chat::ChatTypeBound& chatType) {
    int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    bool trusted = message.signature && !message.hasExpiredServer(now); // verifyChatTrusted
    std::string decorated = chatType.decorate(message.decoratedContent()).getString(); // MinecraftServer.logChatMessage
    if (trusted) log::info("{}", decorated);
    else log::info("[Not Secure] {}", decorated);
    for (auto& p : players_) { // OutgoingChatMessage: disguised from the server, else player chat
        if (!p->game) continue;
        if (message.isSystem()) p->game->sendDisguisedChatMessage(message.decoratedContent(), chatType);
        else p->game->sendPlayerChatMessage(message, chatType);
    }
    (void)sender; // (text filtering would report fully filtered messages back to it)
}

void PlayerList::broadcastChatSession(ServerPlayer& player) {
    Packet p(pk::PLAYER_INFO_UPDATE);
    p.writeByte(1 << 1); // INITIALIZE_CHAT
    p.writeVarInt(1);
    p.writeUUID(player.profile().id);
    p.writeBool(player.chatSession.has_value());
    if (player.chatSession) player.chatSession->write(p);
    broadcastAll(p);
}

bool PlayerList::disconnectAllPlayersWithProfile(const UUID& id) {
    std::vector<ServerPlayer*> dupes;
    for (const auto& p : players_)
        if (p->profile().id == id) dupes.push_back(p.get());
    for (auto* p : dupes) p->connection().disconnect(Component::translatable("multiplayer.disconnect.duplicate_login"));
    return !dupes.empty();
}

void PlayerList::sendPlayerInfo(Connection& to, const std::vector<ServerPlayer*>& entries) {
    // All eight ClientboundPlayerInfoUpdatePacket actions, written in enum order.
    Packet p(pk::PLAYER_INFO_UPDATE);
    p.writeByte(0xff);
    p.writeVarInt(static_cast<int32_t>(entries.size()));
    for (auto* e : entries) {
        p.writeUUID(e->profile().id);
        p.writeUtf(e->profile().name); // ADD_PLAYER
        writeProfileProperties(p, e->profile());
        p.writeBool(e->chatSession.has_value()); // INITIALIZE_CHAT
        if (e->chatSession) e->chatSession->write(p);
        p.writeVarInt(static_cast<int>(e->gameMode)); // UPDATE_GAME_MODE
        p.writeBool(true);             // UPDATE_LISTED
        p.writeVarInt(e->latencyMs);   // UPDATE_LATENCY
        p.writeBool(false);            // UPDATE_DISPLAY_NAME
        p.writeVarInt(0);              // UPDATE_LIST_ORDER
        p.writeBool(true);             // UPDATE_HAT
    }
    to.send(p);
}

void PlayerList::loadOps() {
    try {
        ops_.load();
    } catch (const std::exception& e) {
        log::warn("Failed to load operators list: {}", e.what());
    }
}

void PlayerList::op(const NameAndId& user) {
    const ServerOpList::Entry* old = ops_.get(user.id);
    ops_.add({user, server_.properties().opPermissionLevel, old && old->bypassesPlayerLimit});
    if (ServerPlayer* p = getPlayer(user.id)) sendPlayerPermissionLevel(*p);
}

void PlayerList::deop(const NameAndId& user) {
    if (!ops_.remove(user.id)) return;
    if (ServerPlayer* p = getPlayer(user.id)) sendPlayerPermissionLevel(*p);
}

void PlayerList::sendPlayerPermissionLevel(ServerPlayer& player) {
    // ClientboundEntityEventPacket: 24 + the level (PERMISSION_LEVEL_ALL ... OWNERS)
    Packet ev(pk::ENTITY_EVENT);
    ev.writeInt(player.id());
    ev.writeByte(static_cast<uint8_t>(24 + server_.getProfilePermissions(player.profile().id)));
    player.connection().send(ev);
    server_.commands().sendCommands(player);
}

void PlayerList::placeNewPlayer(Connection& conn, GameProfile profile, ClientInformation info) {
    auto oldProfile = server_.nameToIdCache().get(profile.id);
    std::string oldName = oldProfile ? oldProfile->name : profile.name;
    server_.nameToIdCache().add({profile.id, profile.name});
    ServerLevel& level = server_.overworld();
    const auto& props = server_.properties();
    auto owned = std::make_unique<ServerPlayer>(server_.nextEntityId(), std::move(profile), level, conn, std::move(info));
    ServerPlayer& player = *owned;
    const auto& spawn = level.spawn();
    player.x = spawn.x + 0.5;
    player.y = spawn.y;
    player.z = spawn.z + 0.5;
    player.gameMode = server_.defaultGameType();
    if (auto* storage = server_.storage()) {
        if (auto tag = storage->loadPlayer(player.profile().id)) player_data::load(player, *tag);
    }

    auto listener = std::make_unique<ServerGamePacketListener>(server_, conn, player);
    auto* game = listener.get();
    conn.setListener(std::move(listener));

    // ClientboundLoginPacket
    Packet login(pk::LOGIN);
    login.writeInt(player.id());
    login.writeBool(props.hardcore);
    login.writeVarInt(1);
    login.writeUtf(level.dimension());
    login.writeVarInt(props.maxPlayers);
    login.writeVarInt(props.viewDistance);
    login.writeVarInt(props.simulationDistance);
    const GameRules& rules = server_.gameRules();
    login.writeBool(rules.getBool(GameRules::ReducedDebugInfo));
    login.writeBool(!rules.getBool(GameRules::ImmediateRespawn)); // show death screen
    login.writeBool(rules.getBool(GameRules::LimitedCrafting));
    writeCommonSpawnInfo(login, player);
    login.writeBool(server_.usesAuthentication()); // online mode
    login.writeBool(server_.enforceSecureProfile()); // enforces secure chat
    conn.send(login);

    Packet difficulty(pk::CHANGE_DIFFICULTY);
    difficulty.writeVarInt(difficultyId(props.difficulty));
    difficulty.writeBool(false);
    conn.send(difficulty);

    game->sendAbilities();

    Packet held(pk::SET_HELD_SLOT);
    held.writeVarInt(player.inventory.selected());
    conn.send(held);

    Packet recipes(pk::UPDATE_RECIPES);
    recipes::writeUpdateRecipes(recipes);
    conn.send(recipes);
    sendPlayerPermissionLevel(player);

    game->teleport(player.x, player.y, player.z, player.yRot, player.xRot);

    players_.push_back(std::move(owned));
    std::vector<ServerPlayer*> all;
    for (auto& p : players_) all.push_back(p.get());
    sendPlayerInfo(conn, all);
    for (auto& other : players_)
        if (other.get() != &player) sendPlayerInfo(other->connection(), {&player});

    Packet spawnPos(pk::SET_DEFAULT_SPAWN_POSITION);
    spawnPos.writeUtf(level.dimension());
    spawnPos.writeBlockPos(spawn.x, spawn.y, spawn.z);
    spawnPos.writeFloat(spawn.yaw);
    spawnPos.writeFloat(spawn.pitch);
    conn.send(spawnPos);

    sendTimeSync(conn, true);
    player.inventoryMenu->setSynchronizer(conn); // ServerPlayer.initInventoryMenu
    // PlayerList.sendActivePlayerEffects
    for (const auto& [id, effect] : player.activeEffects()) {
        Packet p(pk::UPDATE_MOB_EFFECT);
        p.writeVarInt(player.id());
        effect.writeUpdatePacket(p, false);
        conn.send(p);
    }

    Packet waitForChunks(pk::GAME_EVENT);
    waitForChunks.writeByte(13); // LEVEL_CHUNKS_LOAD_START
    waitForChunks.writeFloat(0);
    conn.send(waitForChunks);

    player.updateChunkTracking(props.viewDistance);
    entityTracker_.addEntity(player); // ServerLevel.addNewPlayer -> ChunkMap.addEntity

    log::info("{}[/{}] logged in with entity id {} at ({:.1f}, {:.1f}, {:.1f})", player.profile().name, conn.remoteAddress(),
              player.id(), player.x, player.y, player.z);
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    broadcastSystemMessage((lower(player.profile().name) == lower(oldName)
                                ? Component::translatable("multiplayer.player.joined", {player.displayName()})
                                : Component::translatable("multiplayer.player.joined.renamed", {player.displayName(), Component::literal(oldName)}))
                               .withColor("yellow"));
}

void PlayerList::writeCommonSpawnInfo(Packet& p, ServerPlayer& player) {
    // ServerPlayer.createCommonSpawnInfo
    ServerLevel& level = player.level();
    p.writeVarInt(registries::id("minecraft:dimension_type", level.dimensionType()).value_or(0));
    p.writeUtf(level.dimension());
    p.writeLong(level.obfuscatedSeed());
    p.writeVarInt(static_cast<int>(player.gameMode));
    p.writeVarInt(0);    // previous game type: none
    p.writeBool(false);  // debug world
    p.writeBool(level.isFlat());
    p.writeBool(player.lastDeathLocation.has_value()); // GlobalPos
    if (const auto& death = player.lastDeathLocation) {
        p.writeUtf(death->first);
        p.writeBlockPos(death->second.x, death->second.y, death->second.z);
    }
    p.writeVarInt(0);    // portal cooldown
    p.writeVarInt(level.seaLevel());
}

ServerPlayer& PlayerList::respawn(ServerPlayer& old) {
    // PlayerList.respawn(player, keepAllPlayerData=false): a new ServerPlayer for the connection,
    // with the same entity id, restored from the old one.
    ServerPlayer::RespawnTarget target = old.findRespawnPositionAndUseSpawnBlock(true);
    ServerLevel& level = old.level();
    auto it = std::find_if(players_.begin(), players_.end(), [&](const auto& p) { return p.get() == &old; });
    std::unique_ptr<ServerPlayer> oldOwned = std::move(*it);
    players_.erase(it);
    if (!old.removed) { // removePlayerImmediately(player, KILLED)
        old.triggerOnDeathMobEffects(level);
        old.removeFromLevel(level);
    }
    Connection& conn = old.connection();
    auto fresh = std::make_unique<ServerPlayer>(old.id(), old.profile(), level, conn, old.clientInfo);
    ServerPlayer& player = *fresh;
    player.restoreFrom(old, false);
    if (!target.missingRespawnBlock) player.respawn = old.respawn; // copyRespawnPosition
    player.x = target.pos.x, player.y = target.pos.y, player.z = target.pos.z; // snapTo
    player.yRot = target.yaw, player.xRot = target.pitch;
    player.setYHeadRot(player.yRot);
    old.game->setPlayer(player);
    if (target.missingRespawnBlock) {
        Packet noBlock(pk::GAME_EVENT);
        noBlock.writeByte(0); // NO_RESPAWN_BLOCK_AVAILABLE
        noBlock.writeFloat(0.0f);
        conn.send(noBlock);
    }
    Packet respawnPacket(pk::RESPAWN);
    writeCommonSpawnInfo(respawnPacket, player);
    respawnPacket.writeByte(0); // dataToKeep: nothing
    conn.send(respawnPacket);
    player.game->teleport(player.x, player.y, player.z, player.yRot, player.xRot);
    const auto& spawn = level.spawn();
    Packet spawnPos(pk::SET_DEFAULT_SPAWN_POSITION);
    spawnPos.writeUtf(level.dimension());
    spawnPos.writeBlockPos(spawn.x, spawn.y, spawn.z);
    spawnPos.writeFloat(spawn.yaw);
    spawnPos.writeFloat(spawn.pitch);
    conn.send(spawnPos);
    Packet difficulty(pk::CHANGE_DIFFICULTY);
    difficulty.writeVarInt(difficultyId(server_.properties().difficulty));
    difficulty.writeBool(false);
    conn.send(difficulty);
    Packet xp(pk::SET_EXPERIENCE);
    xp.writeFloat(player.experienceProgress);
    xp.writeVarInt(player.experienceLevel);
    xp.writeVarInt(player.totalExperience);
    conn.send(xp);
    for (const auto& [id, effect] : player.activeEffects()) { // sendActivePlayerEffects
        Packet p(pk::UPDATE_MOB_EFFECT);
        p.writeVarInt(player.id());
        effect.writeUpdatePacket(p, false);
        conn.send(p);
    }
    // sendLevelInfo (no world border or weather yet)
    sendTimeSync(conn, true);
    conn.send(spawnPos);
    Packet waitForChunks(pk::GAME_EVENT);
    waitForChunks.writeByte(13); // LEVEL_CHUNKS_LOAD_START
    waitForChunks.writeFloat(0);
    conn.send(waitForChunks);
    sendPlayerPermissionLevel(player);
    players_.push_back(std::move(fresh));
    player.updateChunkTracking(server_.properties().viewDistance); // ChunkMap.addEntity -> updatePlayerStatus
    entityTracker_.addEntity(player); // ServerLevel.addRespawnedPlayer
    player.inventoryMenu->setSynchronizer(conn); // initInventoryMenu
    player.setHealth(player.health());
    // (a respawn anchor's deplete sound: anchors don't work in the overworld)
    updateSleepingPlayerList();
    return player;
}

void PlayerList::remove(ServerPlayer& player) {
    UUID id = player.profile().id;
    if (player.isSleeping() && player.game) player.game->stopSleepInBed(true, false); // ServerPlayer.disconnect
    save(player);
    // Player.remove: the crafting grid and an open menu are emptied into the world.
    player.disconnected = true;
    player.inventoryMenu->removed(player);
    if (player.containerMenu != player.inventoryMenu.get()) player.doCloseContainer();
    entityTracker_.removeEntity(player); // (ServerLevel.removePlayerImmediately -> ChunkMap.removeEntity)
    std::erase_if(players_, [&](const auto& p) { return p.get() == &player; });
    updateSleepingPlayerList(); // (onTrackingEnd)

    Packet removeInfo(pk::PLAYER_INFO_REMOVE);
    removeInfo.writeVarInt(1);
    removeInfo.writeUUID(id);
    broadcastAll(removeInfo);
}

void PlayerList::broadcastAll(const Packet& packet, const ServerPlayer* except) {
    for (auto& p : players_)
        if (p.get() != except) p->connection().send(packet);
}

void PlayerList::broadcastSystemMessage(const Component& message) {
    log::info("{}", message.getString());
    Packet p(pk::SYSTEM_CHAT);
    nbt::writeNetwork(p, message.toNbt());
    p.writeBool(false);
    broadcastAll(p);
}

void PlayerList::save(ServerPlayer& player) {
    if (auto* storage = server_.storage()) {
        if (!storage->savePlayer(player.profile().id, player_data::save(player)))
            log::error("Failed to save player data for {}", player.profile().name);
    }
}

void PlayerList::saveAll() {
    for (auto& p : players_) save(*p);
}

void PlayerList::sendTimeSync(Connection& to, bool fullClocks) {
    // ClientboundSetTimePacket: game time plus clock states (ServerClockManager.createFullSyncPacket).
    auto& clocks = server_.clockManager();
    bool advance = server_.advanceTime();
    Packet p(pk::SET_TIME);
    p.writeLong(clocks.gameTime());
    if (!fullClocks) {
        p.writeVarInt(0);
    } else {
        p.writeVarInt(clocks.count());
        for (int i = 0; i < clocks.count(); i++) {
            const auto& c = clocks.clock(i);
            p.writeVarInt(i); // Holder<WorldClock> registry id
            p.writeVarLong(c.totalTicks);
            p.writeFloat(c.partialTick);
            p.writeFloat(c.paused || !advance ? 0.0f : c.rate);
        }
    }
    to.send(p);
}

void PlayerList::broadcastTime(bool fullClocks) {
    for (auto& p : players_) sendTimeSync(p->connection(), fullClocks);
}

namespace {
// SleepStatus.sleepersNeeded with players_sleeping_percentage 100.
int sleepersNeeded(int active) { return std::max(1, static_cast<int>(std::ceil(active * 100 / 100.0f))); }
} // namespace

void PlayerList::updateSleepingPlayerList() {
    // SleepStatus.update
    int oldActive = activePlayers_, oldSleeping = sleepingPlayers_;
    activePlayers_ = sleepingPlayers_ = 0;
    for (auto& p : players_) {
        if (p->gameMode == GameType::Spectator) continue;
        activePlayers_++;
        if (p->isSleeping()) sleepingPlayers_++;
    }
    bool changed = (oldSleeping > 0 || sleepingPlayers_ > 0) && (oldActive != activePlayers_ || oldSleeping != sleepingPlayers_);
    if (players_.empty() || !changed) return;
    // ServerLevel.announceSleepStatus
    Component message = sleepingPlayers_ >= sleepersNeeded(activePlayers_)
                            ? Component::translatable("sleep.skipping_night")
                            : Component::translatable("sleep.players_sleeping", {Component::ofInt(sleepingPlayers_),
                                                                                 Component::ofInt(sleepersNeeded(activePlayers_))});
    for (auto& p : players_)
        if (p->game) p->game->sendOverlay(message);
}

void PlayerList::broadcastLightChanges() {
    // ChunkHolder.broadcastChanges: changed light sections go to the players that have the chunk
    // on the border of what they see (inside, clients work light out themselves).
    ServerLevel& level = server_.overworld();
    for (const auto& change : level.takeLightChanges()) {
        std::optional<Packet> packet;
        for (auto& p : players_) {
            if (!p->hasChunk(change.pos)) continue;
            bool border = false; // ChunkMap.isChunkOnTrackedBorder
            for (int dx = -1; dx <= 1 && !border; dx++)
                for (int dz = -1; dz <= 1 && !border; dz++)
                    if ((dx != 0 || dz != 0) && !p->hasChunk({change.pos.x + dx, change.pos.z + dz})) border = true;
            if (!border) continue;
            if (!packet) {
                packet.emplace(pk::LIGHT_UPDATE);
                packet->writeVarInt(change.pos.x);
                packet->writeVarInt(change.pos.z);
                level.writeLightData(*packet, change.pos, &change.sky, &change.block);
            }
            p->connection().send(*packet);
        }
    }
}

void PlayerList::broadcastBlockChanges() {
    ServerLevel& level = server_.overworld();
    broadcastLightChanges();
    for (const auto& change : level.takeChanges()) {
        std::optional<Packet> packet;
        if (change.positions.size() == 1) {
            BlockPos pos = change.positions[0];
            packet.emplace(pk::BLOCK_UPDATE);
            packet->writeBlockPos(pos.x, pos.y, pos.z);
            packet->writeVarInt(static_cast<int32_t>(level.getBlockState(pos)));
        } else {
            packet.emplace(pk::SECTION_BLOCKS_UPDATE);
            packet->writeLong(change.sectionPos);
            packet->writeVarInt(static_cast<int32_t>(change.positions.size()));
            for (BlockPos pos : change.positions) {
                int64_t local = (pos.x & 15) << 8 | (pos.z & 15) << 4 | (pos.y & 15);
                packet->writeVarLong(static_cast<int64_t>(level.getBlockState(pos)) << 12 | local);
            }
        }
        for (auto& p : players_)
            if (p->hasChunk(change.chunk)) p->connection().send(*packet);
        // ChunkHolder.broadcastBlockEntityIfNeeded: block entities that override getUpdatePacket.
        for (BlockPos pos : change.positions) {
            auto data = blockEntityUpdatePacket(level, pos);
            if (!data) continue;
            for (auto& p : players_)
                if (p->hasChunk(change.chunk)) p->connection().send(*data);
        }
    }
}

std::optional<Packet> PlayerList::blockEntityUpdatePacket(ServerLevel& level, BlockPos pos) {
    auto* be = level.getChunk({pos.x >> 4, pos.z >> 4}).blockEntityAt(pos.x, pos.y, pos.z);
    if (!be || blocks::blockOf(level.getBlockState(pos)) != be->blockAtLoad) return std::nullopt;
    std::string type = be->tag.getString("id");
    if (!block_entity::sendsUpdates(type)) return std::nullopt;
    Packet data(pk::BLOCK_ENTITY_DATA);
    data.writeBlockPos(pos.x, pos.y, pos.z);
    data.writeVarInt(registries::id("minecraft:block_entity_type", type).value_or(0));
    nbt::writeNetwork(data, nbt::Tag(block_entity::getUpdateTag(be->tag)));
    return data;
}

void PlayerList::tick() {
    int viewDistance = server_.properties().viewDistance;
    // SignBlockEntity.tick: an editor who left or walked away may no longer send text.
    server_.overworld().tickSignEditors([&](BlockPos pos, int id) {
        for (auto& p : players_)
            if (p->id() == id) return p->isWithinBlockInteractionRange(pos, 4.0);
        return false;
    });
    // ServerLevel.tick: when enough players sleep long enough, the night is skipped.
    if (sleepingPlayers_ > 0 && sleepingPlayers_ >= sleepersNeeded(activePlayers_)) {
        int deep = 0;
        for (auto& p : players_) deep += p->isSleeping() && p->sleepCounter >= 100; // Player.isSleepingLongEnough
        if (deep >= sleepersNeeded(activePlayers_)) {
            // ServerClockManager.moveToTimeMarker(overworld, wake_up_from_sleep: tick 0 of the 24000 day)
            if (auto* clock = server_.clockManager().byName("minecraft:overworld"); clock && server_.advanceTime()) {
                int64_t into = clock->totalTicks % 24000;
                if (into != 0) {
                    clock->totalTicks += 24000 - into;
                    clock->partialTick = 0;
                    broadcastTime(true);
                }
            }
            sleepingPlayers_ = 0; // wakeUpAllPlayers
            for (auto& p : players_)
                if (p->isSleeping()) p->game->stopSleepInBed(false, false);
        }
    }
    if (server_.tickCount() % 20 == 0) broadcastTime(false);
    for (auto& p : players_) {
        if (p->removed) continue; // (dead and gone from the ChunkMap until it respawns)
        p->updateChunkTracking(viewDistance);
        p->chunkSender().sendNextChunks(*p);
    }
    // Refresh tab-list latency every 30 seconds, like PlayerList.tick.
    if (server_.tickCount() % 600 == 0 && !players_.empty()) {
        Packet p(pk::PLAYER_INFO_UPDATE);
        p.writeByte(1 << 4); // UPDATE_LATENCY
        p.writeVarInt(playerCount());
        for (auto& pl : players_) {
            p.writeUUID(pl->profile().id);
            p.writeVarInt(pl->latencyMs);
        }
        broadcastAll(p);
    }
}

} // namespace mc
