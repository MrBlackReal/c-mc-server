#pragma once

#include "server/level/entity_tracker.hpp"
#include <memory>
#include <unordered_map>
#include <vector>

#include "network/chat/component.hpp"
#include "server/level/server_player.hpp"
#include "server/players/user_lists.hpp"

namespace mc {

class MinecraftServer;
class Packet;

// Port of PlayerList: joining, leaving and broadcasting.
class PlayerList {
public:
    // ChunkMap's entity tracking (players included).
    EntityTracker& entityTracker() { return entityTracker_; }
    // Light sections that changed, as ClientboundLightUpdatePacket (also before a chunk is sent).
    void broadcastLightChanges();
    explicit PlayerList(MinecraftServer& server) : server_(server), entityTracker_(server) {}

    ServerPlayer* getPlayer(const UUID& id) const;
    ServerPlayer* getPlayerByName(std::string_view name) const;
    const std::vector<std::unique_ptr<ServerPlayer>>& players() const { return players_; }
    int playerCount() const { return static_cast<int>(players_.size()); }

    // Returns a reason if the player may not join.
    std::optional<Component> canPlayerLogin(const GameProfile& profile) const;
    void placeNewPlayer(Connection& connection, GameProfile profile, ClientInformation info);
    // PlayerList.disconnectAllPlayersWithProfile: kicks players with this id (logging in twice).
    bool disconnectAllPlayersWithProfile(const UUID& id);
    void remove(ServerPlayer& player);
    // PlayerList.respawn: the dead player comes back as a new ServerPlayer (returned) for the same
    // connection and entity id.
    ServerPlayer& respawn(ServerPlayer& player);

    void broadcastAll(const Packet& packet, const ServerPlayer* except = nullptr);
    // PlayerList.broadcastChatMessage: to everyone, as player chat (or disguised, from the
    // server); logged, "[Not Secure]" unless signed and recent.
    void broadcastChatMessage(const chat::PlayerChatMessage& message, ServerPlayer* sender, const chat::ChatTypeBound& chatType);
    // ClientboundPlayerInfoUpdatePacket(INITIALIZE_CHAT): the player's chat session to everyone.
    void broadcastChatSession(ServerPlayer& player);
    void broadcastSystemMessage(const Component& message);

    void tick();
    // ServerChunkCache.broadcastChangedChunks: light and block changes to the players that have
    // the chunks (from the level tick, after the chunk ticks).
    void broadcastBlockChanges();

    // Operators (ops.json): DedicatedPlayerList.loadOps, PlayerList.op/deop/isOp.
    void loadOps();
    const ServerOpList& ops() const { return ops_; }
    bool isOp(const UUID& id) const { return ops_.contains(id); }
    void op(const NameAndId& user);
    void deop(const NameAndId& user);
    // PlayerList.sendPlayerPermissionLevel: the op level as an entity event, then the command tree
    // the player may now use.
    void sendPlayerPermissionLevel(ServerPlayer& player);

    // PlayerList.saveAll: players/data/<uuid>.dat
    void saveAll();
    void save(ServerPlayer& player);

    void sendTimeSync(Connection& to, bool fullClocks);
    void broadcastTime(bool fullClocks);
    // ServerLevel.updateSleepingPlayerList: counts sleepers and tells everyone.
    void updateSleepingPlayerList();
    // BlockEntity.getUpdatePacket: ClientboundBlockEntityDataPacket for a block entity whose type
    // sends updates (signs, banners, ...), else nothing.
    static std::optional<Packet> blockEntityUpdatePacket(ServerLevel& level, BlockPos pos);

private:
    void sendPlayerInfo(Connection& to, const std::vector<ServerPlayer*>& entries);
    void writeCommonSpawnInfo(Packet& p, ServerPlayer& player);

    MinecraftServer& server_;
    EntityTracker entityTracker_;
    std::vector<std::unique_ptr<ServerPlayer>> players_;
    int activePlayers_ = 0, sleepingPlayers_ = 0; // SleepStatus
    ServerOpList ops_{"ops.json"};
};

} // namespace mc
